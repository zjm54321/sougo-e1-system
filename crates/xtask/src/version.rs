//! UTC Android-style identities backed by Git tags and a locked local daily counter.
use std::{fs, process::Command, time::{SystemTime, UNIX_EPOCH}};

use anyhow::{ensure, Context, Result};
use serde::{Deserialize, Serialize};

use crate::{
    cli::{Profile, VersionArgs, VersionFormat},
    common::{self, Lock, Paths},
};

#[derive(Debug, Deserialize, Serialize)]
pub struct BuildVersion {
    pub tag: String,
    pub next_tag: String,
    pub git_hash: String,
    pub profile: Profile,
    pub build_type: String,
    pub build_date: String,
    pub build_id: String,
}

#[derive(Default, Deserialize, Serialize)]
struct Counter { date: String, sequence: u16 }

pub fn epoch() -> Result<u64> {
    match std::env::var("SOURCE_DATE_EPOCH") {
        Ok(value) if value != "315532800" => value.parse().context("invalid SOURCE_DATE_EPOCH"),
        _ => Ok(SystemTime::now().duration_since(UNIX_EPOCH)?.as_secs()),
    }
}

/// Gregorian civil date from Unix days, with no host date command or locale.
pub fn civil_date(days: u64) -> (i64, u32, u32) {
    let z = days as i64 + 719468;
    let era = z / 146097;
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let year = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = mp + if mp < 10 { 3 } else { -9 };
    (year + i64::from(month <= 2), month as u32, day as u32)
}

fn date_parts(date: &str) -> Result<(u32, u32, u32)> {
    ensure!(date.len() == 6 && date.bytes().all(|c| c.is_ascii_digit()), "date must be YYMMDD");
    let year = 2000 + date[..2].parse::<u32>()?;
    let month = date[2..4].parse::<u32>()?;
    let day = date[4..].parse::<u32>()?;
    ensure!((1..=12).contains(&month), "invalid month in YYMMDD");
    let leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    let limit = [31, if leap { 29 } else { 28 }, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31][month as usize - 1];
    ensure!(day > 0 && day <= limit, "invalid day in YYMMDD");
    Ok((year, month, day))
}

pub fn timestamp() -> Result<String> {
    if let Ok(explicit) = std::env::var("KBUILD_BUILD_TIMESTAMP") {
        if !explicit.is_empty() { return Ok(explicit); }
    }
    let epoch = epoch()?;
    let days = epoch / 86400;
    let (year, month, day) = civil_date(days);
    let weekday = ["Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"][(days % 7) as usize];
    let month_name = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"][month as usize - 1];
    Ok(format!("{weekday} {month_name} {day:2} {:02}:{:02}:{:02} UTC {year}",
        epoch / 3600 % 24, epoch / 60 % 60, epoch % 60))
}

pub fn next_sequence(date: &str, tags: &str, previous: u16) -> Result<u16> {
    date_parts(date)?;
    let prefix = format!("SE1A.{date}.");
    let maximum = tags.lines().filter_map(|tag| {
        let suffix = tag.strip_prefix(&prefix)?.split('-').next()?;
        (suffix.len() == 3 && suffix.bytes().all(|c| c.is_ascii_digit()))
            .then(|| suffix.parse::<u16>().ok()).flatten()
    }).max().unwrap_or(0).max(previous);
    ensure!(maximum < 999, "daily SE1A build sequence exhausted");
    Ok(maximum + 1)
}

fn pinned_tag(tag: &str) -> Result<(String, u16)> {
    let body = tag.strip_prefix("SE1A.").context("release tag must start with SE1A.")?;
    let (date, sequence) = body.split_once('.').context("release tag must be SE1A.YYMMDD.NNN")?;
    date_parts(date)?;
    ensure!(sequence.len() == 3 && sequence.bytes().all(|byte| byte.is_ascii_digit()), "release tag sequence must be three digits");
    let sequence: u16 = sequence.parse()?;
    ensure!(sequence > 0, "release tag sequence must be positive");
    Ok((date.into(), sequence))
}

pub fn resolve(paths: &Paths, profile: Profile, requested: Option<&str>) -> Result<BuildVersion> {
    // Version discovery must not create firmware output directories.
    let state_dir = paths.repo.join("target/version");
    fs::create_dir_all(&state_dir)?;
    let _lock = Lock::acquire(&state_dir.join("counter.lock"))?;
    let state_path = state_dir.join("counter.json");
    let now = SystemTime::now().duration_since(UNIX_EPOCH)?.as_secs();
    let (y, m, d) = civil_date(now / 86400);
    let pinned = std::env::var("E1_TAG_OVERRIDE").ok().map(|tag| pinned_tag(&tag)).transpose()?;
    let date = pinned.as_ref().map(|(date, _)| date.clone()).or_else(|| requested.map(str::to_owned)).or_else(|| std::env::var("E1_DATE_YYMMDD").ok())
        .unwrap_or_else(|| format!("{:02}{m:02}{d:02}", y % 100));
    let (year, month, day) = date_parts(&date)?;
    let git_hash = common::text(Command::new("git").arg("-C").arg(&paths.repo).args(["rev-parse", "--short=7", "HEAD"]))?;
    ensure!(git_hash.bytes().all(|c| c.is_ascii_hexdigit()), "invalid Git commit hash");
    let tags = common::text(Command::new("git").arg("-C").arg(&paths.repo).args(["tag", "--list"]).arg(format!("SE1A.{date}.*")))?;
    let previous: Counter = if state_path.is_file() {
        serde_json::from_slice(&fs::read(&state_path)?)?
    } else { Counter::default() };
    let sequence = if let Some((_, sequence)) = &pinned { *sequence }
        else { next_sequence(&date, &tags, if previous.date == date { previous.sequence } else { 0 })? };
    let tag = format!("SE1A.{date}.{sequence:03}");
    let info = BuildVersion {
        next_tag: if sequence < 999 { format!("SE1A.{date}.{:03}", sequence + 1) } else { String::new() },
        build_id: format!("{tag}-g{git_hash}-{profile}"),
        tag, git_hash, profile,
        build_type: profile.build_type().into(),
        build_date: format!("{year:04}-{month:02}-{day:02}"),
    };
    if pinned.is_none() {
        let temporary = state_dir.join("counter.json.new");
        common::write(&temporary, serde_json::to_vec(&Counter { date, sequence })?)?;
        fs::rename(temporary, state_path)?;
    }
    Ok(info)
}

pub fn run(paths: &Paths, args: &VersionArgs) -> Result<()> {
    let info = resolve(paths, args.profile, args.date.as_deref())?;
    match args.format {
        VersionFormat::Json => println!("{}", serde_json::to_string(&info)?),
        VersionFormat::Plain => println!("{}", info.build_id),
        VersionFormat::Tag => println!("{}", info.tag),
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn android_sequence_uses_today_tags_and_local_counter() {
        assert_eq!(next_sequence("261206", "SE1A.261205.999\nSE1A.261206.007\nSE1A.261206.010-gabc-release", 8).unwrap(), 11);
    }
    #[test]
    fn android_sequence_resets_each_day() {
        assert_eq!(next_sequence("261207", "SE1A.261206.999", 0).unwrap(), 1);
    }
    #[test]
    fn android_sequence_rejects_overflow() {
        assert!(next_sequence("261206", "SE1A.261206.999", 0).is_err());
    }
    #[test]
    fn android_date_rejects_noncalendar_input() {
        assert!(next_sequence("260230", "", 0).is_err());
    }
    #[test]
    fn utc_date_matches_2026_december_6() {
        assert_eq!(civil_date(20793), (2026, 12, 6));
    }
    #[test]
    fn civil_epoch_is_1970_january_1() {
        assert_eq!(civil_date(0), (1970, 1, 1));
    }
    #[test]
    fn release_override_keeps_the_requested_tag_across_build_stages() {
        assert_eq!(pinned_tag("SE1A.261207.001").unwrap(), ("261207".into(), 1));
        for invalid in ["SE1A.261207.000", "SE1A.260230.001", "SE1A.261207.1", "SE1A.261207.001-extra"] {
            assert!(pinned_tag(invalid).is_err());
        }
    }
}
