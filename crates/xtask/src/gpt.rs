//! Native primary/backup GPT generation; this module never opens block devices.
use anyhow::{ensure, Context, Result};
use serde::Serialize;
use sha2::{Digest, Sha256};

use crate::{cli::{GptArgs, Layout}, common::{self, bytes, u32le, u64le, Paths}};

const SECTOR: usize = 512;
const ARRAY_BYTES: usize = 128 * 128;
#[cfg(test)]
const MIB_SECTORS: u64 = 2048;

#[derive(Clone, Debug, PartialEq, Eq, Serialize)]
pub struct Partition {
    pub name: String,
    pub first_lba: u64,
    pub last_lba: u64,
}

pub fn layout(kind: Layout, sectors: u64) -> Result<Vec<Partition>> {
    ensure!(sectors > 33, "disk too small for GPT");
    let mut parts = Vec::new();
    let mut add = |name: &str, first: u64, count: u64| -> Result<()> {
        ensure!(count > 0, "empty partition");
        parts.push(Partition { name: name.into(), first_lba: first,
            last_lba: first.checked_add(count - 1).context("partition size overflow")? });
        Ok(())
    };
    match kind {
        Layout::Clean => {
            // LBA 34..0x1fff remains reserved for the stock BootROM IDB.
            // The environment stays at the finalized mainline offset, 0x900000.
            let board = e1_core::Board::load()?;
            for partition in board.storage.partitions {
                let count = if partition.grow {
                    sectors.checked_sub(33 + partition.first_lba).context("disk too small for clean layout")?
                } else { partition.sectors };
                add(&partition.label, partition.first_lba, count)?;
            }
        }
        Layout::LegacyAb => {
            for (name, first, count) in [
                ("uboot", 0x2000, 0x1000), ("trust", 0x3000, 0x1000),
                ("misc", 0x4000, 0x800), ("uboot_env", 0x4800, 0x800),
                ("resource", 0x5000, 0x2000), ("boot_a", 0x7000, 0x10000),
                ("boot_b", 0x17000, 0x10000), ("oem", 0x27000, 0x20000),
                ("log", 0x47000, 0x2000), ("rootfs_a", 0x49000, 0x400000),
                ("rootfs_b", 0x449000, 0x400000)] {
                add(name, first, count)?;
            }
            add("data", 0x849000, sectors.checked_sub(33 + 0x849000).context("disk too small for legacy A/B")?)?;
        }
    }
    verify_ranges(&parts, sectors)?;
    Ok(parts)
}

fn verify_ranges(parts: &[Partition], sectors: u64) -> Result<()> {
    ensure!(parts.len() <= 128, "too many GPT partitions");
    for (index, p) in parts.iter().enumerate() {
        ensure!(!p.name.is_empty() && p.name.encode_utf16().count() <= 36, "invalid GPT name");
        ensure!(p.first_lba >= 0x2000 && p.first_lba <= p.last_lba && p.last_lba < sectors - 33, "GPT partition outside usable disk/overlaps IDB");
        ensure!(!parts[..index].iter().any(|q| p.first_lba <= q.last_lba && p.last_lba >= q.first_lba), "overlapping GPT partitions");
        ensure!(!parts[..index].iter().any(|q| p.name == q.name), "duplicate GPT partition name");
    }
    Ok(())
}

fn guid(seed: &[u8]) -> [u8; 16] {
    let hash = Sha256::digest(seed);
    let mut id = [0u8; 16];
    id.copy_from_slice(&hash[..16]);
    id[7] = (id[7] & 15) | 0x40;
    id[8] = (id[8] & 63) | 0x80;
    id
}

fn partition_guid(name: &str) -> [u8; 16] {
    // Preserve the established A/B identities using GPT's mixed-endian encoding.
    match name {
        "rootfs_a" => [0x57, 0x65, 0xa8, 0xb5, 0x5d, 0x52, 0x47, 0x4b, 0x95, 0x35, 0xc7, 0x04, 0xf7, 0xe3, 0x2a, 0x6a],
        "rootfs_b" => [0x57, 0x65, 0xa8, 0xb5, 0x5d, 0x52, 0x47, 0x4b, 0x95, 0x35, 0xc7, 0x04, 0xf7, 0xe3, 0x2a, 0x6b],
        _ => guid(name.as_bytes()),
    }
}

pub fn generate(parts: &[Partition], sectors: u64) -> Result<(Vec<u8>, Vec<u8>)> {
    verify_ranges(parts, sectors)?;
    let mut entries = vec![0u8; ARRAY_BYTES];
    // GPT GUID bytes use mixed-endian UUID encoding.
    let linux = [0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47, 0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4];
    for (i, part) in parts.iter().enumerate() {
        let entry = &mut entries[i * 128..(i + 1) * 128];
        entry[..16].copy_from_slice(&linux);
        entry[16..32].copy_from_slice(&partition_guid(&part.name));
        entry[32..40].copy_from_slice(&part.first_lba.to_le_bytes());
        entry[40..48].copy_from_slice(&part.last_lba.to_le_bytes());
        for (i, c) in part.name.encode_utf16().enumerate() {
            entry[56 + i * 2..58 + i * 2].copy_from_slice(&c.to_le_bytes());
        }
    }
    let entries_crc = crc32fast::hash(&entries);
    let header = |primary: bool| {
        let mut h = vec![0u8; SECTOR];
        h[..8].copy_from_slice(b"EFI PART");
        h[8..12].copy_from_slice(&0x10000u32.to_le_bytes());
        h[12..16].copy_from_slice(&92u32.to_le_bytes());
        for (offset, value) in [(24, if primary { 1 } else { sectors - 1 }),
            (32, if primary { sectors - 1 } else { 1 }), (40, 34), (48, sectors - 34),
            (72, if primary { 2 } else { sectors - 33 })] {
            h[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
        }
        h[56..72].copy_from_slice(&guid(b"e1-emmc"));
        h[80..84].copy_from_slice(&128u32.to_le_bytes());
        h[84..88].copy_from_slice(&128u32.to_le_bytes());
        h[88..92].copy_from_slice(&entries_crc.to_le_bytes());
        let crc = crc32fast::hash(&h[..92]);
        h[16..20].copy_from_slice(&crc.to_le_bytes());
        h
    };
    let mut primary = vec![0u8; SECTOR];
    primary[447..450].copy_from_slice(&[0, 2, 0]);
    primary[450] = 0xee;
    primary[451..454].copy_from_slice(&[255; 3]);
    primary[454..458].copy_from_slice(&1u32.to_le_bytes());
    primary[458..462].copy_from_slice(&u32::try_from((sectors - 1).min(u32::MAX as u64))?.to_le_bytes());
    primary[510..512].copy_from_slice(&[0x55, 0xaa]);
    primary.extend(header(true));
    primary.extend(&entries);
    let mut backup = entries;
    backup.extend(header(false));
    verify_pair(&primary, &backup, sectors)?;
    Ok((primary, backup))
}

pub fn verify_pair(primary: &[u8], backup: &[u8], sectors: u64) -> Result<()> {
    ensure!(primary.len() == 34 * SECTOR && backup.len() == 33 * SECTOR, "GPT image length mismatch");
    ensure!(primary[510..512] == [0x55, 0xaa] && primary[450] == 0xee && u32le(primary, 454)? == 1
        && u32le(primary, 458)? as u64 == (sectors - 1).min(u32::MAX as u64), "protective MBR mismatch");
    let p_entries = &primary[1024..];
    let b_entries = &backup[..ARRAY_BYTES];
    ensure!(p_entries == b_entries, "GPT primary/backup array mismatch");
    ensure!(primary[568..584] == backup[ARRAY_BYTES + 56..ARRAY_BYTES + 72], "GPT disk GUID mismatch");
    for (data, offset, current, other, array) in [(primary, 512, 1, sectors - 1, 2),
        (backup, ARRAY_BYTES, sectors - 1, 1, sectors - 33)] {
        let mut h = bytes::<92>(data, offset)?;
        ensure!(h[..8] == *b"EFI PART" && u32le(&h, 8)? == 0x10000 && u32le(&h, 12)? == 92
            && u32le(&h, 20)? == 0, "invalid GPT signature/revision/header");
        let crc = u32le(&h, 16)?;
        h[16..20].fill(0);
        ensure!(crc32fast::hash(&h) == crc, "GPT header CRC32 mismatch");
        ensure!(u64le(&h, 24)? == current && u64le(&h, 32)? == other && u64le(&h, 40)? == 34
            && u64le(&h, 48)? == sectors - 34 && u64le(&h, 72)? == array
            && u32le(&h, 80)? == 128 && u32le(&h, 84)? == 128, "GPT geometry mismatch");
        ensure!(crc32fast::hash(p_entries) == u32le(&h, 88)?, "GPT array CRC32 mismatch");
    }
    let mut parts = Vec::new();
    let mut ids = Vec::new();
    for entry in p_entries.chunks_exact(128) {
        if entry[..16] == [0; 16] { continue; }
        let id = bytes::<16>(entry, 16)?;
        ensure!(id != [0; 16] && !ids.contains(&id), "invalid/duplicate GPT partition GUID");
        ids.push(id);
        let name: Vec<_> = entry[56..128].chunks_exact(2).map(|c| u16::from_le_bytes([c[0], c[1]])).take_while(|&c| c != 0).collect();
        parts.push(Partition { name: String::from_utf16(&name)?, first_lba: u64le(entry, 32)?, last_lba: u64le(entry, 40)? });
    }
    verify_ranges(&parts, sectors)
}

pub fn run(paths: &Paths, args: &GptArgs) -> Result<()> {
    paths.prepare()?;
    let partitions = layout(args.layout, args.sectors)?;
    let (primary, backup) = generate(&partitions, args.sectors)?;
    common::write(&paths.out.join("gpt_primary.bin"), primary)?;
    common::write(&paths.out.join("gpt_backup.bin"), backup)?;
    common::write(&paths.out.join("gpt.json"), serde_json::to_vec_pretty(&serde_json::json!({
        "sectors": args.sectors, "backup_start_lba": args.sectors - 33, "partitions": partitions,
        "primary_sha256": common::sha256_file(&paths.out.join("gpt_primary.bin"))?,
        "backup_sha256": common::sha256_file(&paths.out.join("gpt_backup.bin"))?
    }))?)?;
    println!("GPT primary/backup CRC32 verified: {}", paths.out.display());
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_layout_has_requested_ab_slot_sizes() {
        let parts = layout(Layout::Clean, 60620800).unwrap();
        assert_eq!(parts.iter().filter(|p| p.name.ends_with("_a") || p.name.ends_with("_b"))
            .map(|p| (p.last_lba - p.first_lba + 1) / MIB_SECTORS).collect::<Vec<_>>(), [2, 2, 32, 32, 512, 512]);
        assert_eq!(parts.iter().map(|p| p.name.as_str()).collect::<Vec<_>>(),
            ["uboot_env", "uboot_a", "uboot_b", "boot_a", "boot_b", "rootfs_a", "rootfs_b", "data"]);
        assert_eq!(parts[0].first_lba, 0x4800);
        assert_eq!(parts[0].last_lba - parts[0].first_lba + 1, MIB_SECTORS);
        assert_eq!(parts[1].last_lba - parts[1].first_lba + 1, 2 * MIB_SECTORS);
    }
    #[test]
    fn clean_slots_and_gpt_writes_never_overlap_stock_idb() {
        let parts = layout(Layout::Clean, 60620800).unwrap();
        assert!(parts.iter().all(|p| p.first_lba > 0x1fff));
        let (primary, _) = generate(&parts, 60620800).unwrap();
        assert_eq!(primary.len() / SECTOR, 34);
    }
    #[test]
    fn data_partition_ends_before_backup_gpt() {
        let parts = layout(Layout::Clean, 60620800).unwrap();
        assert_eq!(parts.last().unwrap().last_lba, 60620800 - 34);
    }
    #[test]
    fn rootfs_guids_preserve_established_ab_identities() {
        assert_eq!(partition_guid("rootfs_a"), [0x57, 0x65, 0xa8, 0xb5, 0x5d, 0x52, 0x47, 0x4b, 0x95, 0x35, 0xc7, 0x04, 0xf7, 0xe3, 0x2a, 0x6a]);
        assert_eq!(partition_guid("rootfs_b")[15], 0x6b);
    }
    #[test]
    fn gpt_primary_backup_crc32_round_trip() {
        let parts = layout(Layout::Clean, 60620800).unwrap();
        let (p, b) = generate(&parts, 60620800).unwrap();
        assert!(verify_pair(&p, &b, 60620800).is_ok());
    }
    #[test]
    fn gpt_rejects_corrupt_header_crc32() {
        let (mut p, b) = generate(&layout(Layout::Clean, 60620800).unwrap(), 60620800).unwrap();
        p[528] ^= 1;
        assert!(verify_pair(&p, &b, 60620800).is_err());
    }
    #[test]
    fn gpt_rejects_overlapping_partitions() {
        let p = Partition { name: "a".into(), first_lba: 0x4000, last_lba: 0x5000 };
        let mut q = p.clone(); q.name = "b".into();
        assert!(generate(&[p, q], 60620800).is_err());
    }
    #[test]
    fn gpt_rejects_disk_too_small_for_slots() {
        assert!(layout(Layout::Clean, 32768).is_err());
    }
}
