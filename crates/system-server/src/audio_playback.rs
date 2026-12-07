use anyhow::{Context, Result, bail, ensure};
use std::{fs, path::Component, sync::{Arc, atomic::{AtomicBool, Ordering}}, time::Duration};
#[derive(Default)]
pub struct Playback {
    session: Option<String>,
    paused: Arc<AtomicBool>,
    stopped: Arc<AtomicBool>,
    worker: Option<std::thread::JoinHandle<()>>,
}
impl Playback {
    fn stop(&mut self) -> Result<()> {
        self.stopped.store(true, Ordering::Release);
        if let Some(worker) = self.worker.take() { worker.join().map_err(|_| anyhow::anyhow!("FLAC playback worker panicked"))?; }
        self.session = None;
        Ok(())
    }
    pub fn control(&mut self, action: &str, session: Option<String>) -> Result<serde_json::Value> {
        match action {
            "play" => {
                if session.is_none() && self.worker.as_ref().is_some_and(|worker| !worker.is_finished()) {
                    self.paused.store(false, Ordering::Release);
                } else {
                    self.stop()?;
                    let id = session.context("play requires a session id")?;
                    ensure!(std::path::Path::new(&id).components().count() == 1 && matches!(std::path::Path::new(&id).components().next(), Some(Component::Normal(_))), "invalid session id");
                    let root = e1_core::runtime::paths().recordings().canonicalize()?;
                    let directory = root.join(&id).canonicalize()?;
                    ensure!(directory.starts_with(&root), "session escapes recordings directory");
                    let mut files: Vec<_> = fs::read_dir(directory)?.filter_map(Result::ok).map(|entry| entry.path())
                        .filter(|path| path.file_name().is_some_and(|name| name.to_string_lossy().starts_with("denoised_")) && path.extension().is_some_and(|ext| ext == "flac")).collect();
                    files.sort();
                    ensure!(!files.is_empty(), "session has no processed FLAC segments");
                    let board = e1_core::Board::load()?;
                    let card = e1_core::find_alsa_card(&board.audio.playback_card_match, "E1_PLAYBACK_CARD")?.parse::<u32>()?;
                    let paused = Arc::new(AtomicBool::new(false));
                    let stopped = Arc::new(AtomicBool::new(false));
                    self.paused = paused.clone();
                    self.stopped = stopped.clone();
                    self.session = Some(id);
                    self.worker = Some(std::thread::spawn(move || {
                        let result = (|| -> Result<()> {
                            for path in files {
                                let mut reader = claxon::FlacReader::open(path)?;
                                let info = reader.streaminfo();
                                ensure!(info.bits_per_sample == 24, "playback requires 24-bit FLAC");
                                let channels = info.channels;
                                let mut pcm = e1_core::pcm::Playback::open_channels(card, info.sample_rate, channels)?;
                                let chunk_bytes = info.sample_rate as usize / 100 * channels as usize * 3;
                                let mut bytes = Vec::with_capacity(chunk_bytes);
                                for sample in reader.samples() {
                                    while paused.load(Ordering::Acquire) && !stopped.load(Ordering::Acquire) { std::thread::sleep(Duration::from_millis(20)); }
                                    if stopped.load(Ordering::Acquire) { return Ok(()); }
                                    bytes.extend_from_slice(&sample?.to_le_bytes()[..3]);
                                    if bytes.len() == chunk_bytes { pcm.write(&mut bytes)?; bytes.clear(); }
                                }
                                ensure!(bytes.len() % (channels as usize * 3) == 0, "incomplete FLAC sample frame");
                                if !bytes.is_empty() { pcm.write(&mut bytes)?; }
                            }
                            Ok(())
                        })();
                        if let Err(error) = result { crate::fault("playback", error); }
                    }));
                }
            }
            "pause" => { self.paused.store(true, Ordering::Release); }
            "stop" => self.stop()?,
            "status" => (),
            _ => bail!("expected play, pause, stop or status"),
        }
        let active = self.worker.as_ref().is_some_and(|worker| !worker.is_finished());
        Ok(serde_json::json!({ "playing": active && !self.paused.load(Ordering::Acquire), "session": active.then_some(self.session.as_ref()).flatten() }))
    }
}
impl Drop for Playback {
    fn drop(&mut self) { let _ = self.stop(); }
}
pub fn volume(percent: u8) -> Result<()> {
    ensure!(percent <= 100, "volume must be 0..100");
    let board = e1_core::Board::load()?;
    let card = e1_core::find_alsa_card(&board.audio.playback_card_match, "E1_PLAYBACK_CARD")?.parse::<u32>()?;
    e1_core::cmd("amixer", &["-c", &card.to_string(), "cset", "name=Headphone Playback Volume", &format!("{percent}%")])?;
    Ok(())
}

pub fn initialize() -> Result<()> {
    let board = e1_core::Board::load()?;
    let card = e1_core::find_alsa_card(&board.audio.playback_card_match, "E1_PLAYBACK_CARD")?;
    // BSP and mainline codec drivers expose different subsets of these controls.
    // Keep routing in the kernel; no playback open/close boot pop is introduced.
    for (name, value) in [("spk switch", "on"), ("Line Out Playback Volume", "3,3"),
        ("Line Out Playback Switch", "on,on"), ("DAC HPMIX Playback Volume", "1,1"),
        ("Headphone Playback Switch", "on,on"), ("Headphone Playback Volume", "26,26"),
        ("Speaker Switch", "on")] {
        if let Err(error) = e1_core::cmd("amixer", &["-c", &card, "cset", &format!("name={name}"), value]) {
            eprintln!("codec control {name}: {error}");
        }
    }
    Ok(())
}
