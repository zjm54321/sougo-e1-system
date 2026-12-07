use anyhow::{Result, ensure};
use e1_core::ipc::RecorderAction;
use rec_core::{array_dsp::{ArrayDsp, ArrayDspConfig, DelayAndSumFrontend}, recorder::{Arguments, native_filter}};
use std::sync::{atomic::{AtomicBool, Ordering}, mpsc};
use std::time::Duration;

static USB_ENABLED: AtomicBool = AtomicBool::new(false);
pub fn usb_enabled(enabled: bool) { USB_ENABLED.store(enabled, Ordering::Release); }

#[derive(Default)]
pub struct Recorder {
    worker: Option<std::thread::JoinHandle<()>>,
    commands: Option<mpsc::Sender<RecorderAction>>,
}
impl Recorder {
    pub fn shutdown(&mut self) -> Result<()> {
        if let Some(commands) = self.commands.take() { let _ = commands.send(RecorderAction::Stop); }
        if let Some(worker) = self.worker.take() {
            worker.join().map_err(|_| anyhow::anyhow!("recorder worker panicked"))?;
        }
        Ok(())
    }
    pub fn status(&self) -> serde_json::Value {
        std::fs::read(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "recorder-status.json")).ok()
            .and_then(|bytes| serde_json::from_slice(&bytes).ok()).unwrap_or_default()
    }
    pub fn control(&mut self, action: RecorderAction) -> Result<()> {
        if self.worker.as_ref().is_some_and(std::thread::JoinHandle::is_finished) {
            self.worker.take().unwrap().join().map_err(|_| anyhow::anyhow!("recorder worker panicked"))?;
            self.commands = None;
        }
        if matches!(action, RecorderAction::Start) {
            ensure!(self.worker.is_none(), "recorder already active");
            let (tx, rx) = mpsc::channel();
            self.commands = Some(tx);
            self.worker = Some(std::thread::spawn(move || {
                if let Err(error) = rec_core::recorder::run_embedded(Arguments::default(), rx) { crate::fault("audio_recorder", error); }
                let status = std::fs::read(e1_core::runtime::fhs(e1_core::runtime::PathRoot::Runtime, "recorder-status.json")).ok().and_then(|bytes| serde_json::from_slice(&bytes).ok()).unwrap_or_default();
                crate::emit(e1_core::SystemEvent::Recorder { status });
            }));
        } else if let Some(commands) = &self.commands { commands.send(action)?; }
        else if !matches!(action, RecorderAction::Stop) { anyhow::bail!("recorder is inactive"); }
        Ok(())
    }
}
impl Drop for Recorder {
    fn drop(&mut self) {
        let _ = self.shutdown();
    }
}

/// Capture, native spatial/mono DSP and packed 24-bit ALSA writes stay in Rust.
fn feed() -> Result<()> {
    let card = e1_core::find_alsa_card("UAC2Gadget", "E1_UAC2_CARD")?.parse::<u32>()?;
    let rate = e1_core::pcm::playback_rate(card)?;
    ensure!(matches!(rate, 48000 | 96000), "UAC2 host has no supported active rate");
    let settings = rec_core::config::MinimalRecConfig::load_default_path()?;
    let config = ArrayDspConfig { sample_rate_hz: rate, mode: settings.dsp_mode,
        denoiser_backend: settings.denoiser_backend, ..ArrayDspConfig::default() };
    let filter = native_filter(config.denoiser_backend, rate, &rec_core::denoiser::default_model_cache())?;
    let spatial = Box::new(DelayAndSumFrontend::new(config.clone())?);
    let mut dsp = ArrayDsp::with_backends(config, spatial, filter)?;
    let mut capture = e1_core::pcm::Capture::open(rate)?;
    let mut playback = e1_core::pcm::Playback::open(card, rate)?;
    let frames = rate as usize / 100;
    let mut raw = vec![0i32; frames * 8];
    let mut mono = vec![0i32; frames];
    let mut packed = vec![0u8; frames * 3];
    let mut filled = 0;
    while USB_ENABLED.load(Ordering::Acquire) && e1_core::pcm::playback_rate(card)? == rate {
        let samples = capture.read()?;
        if samples.is_empty() { std::thread::sleep(Duration::from_millis(2)); continue; }
        for frame in samples.chunks_exact(24) {
            for (channel, value) in frame.chunks_exact(3).enumerate() {
                raw[filled * 8 + channel] = i32::from_le_bytes([value[0], value[1], value[2], if value[2] & 128 == 0 { 0 } else { 255 }]);
            }
            filled += 1;
            if filled == frames {
                dsp.process_into(&raw, &mut mono)?;
                for (sample, bytes) in mono.iter().zip(packed.chunks_exact_mut(3)) { bytes.copy_from_slice(&sample.to_le_bytes()[..3]); }
                playback.write(&mut packed)?;
                filled = 0;
            }
        }
    }
    Ok(())
}
pub fn usb_worker() {
    loop {
        if USB_ENABLED.load(Ordering::Acquire) {
            if let Err(error) = feed() { crate::fault("uac2", error); }
        }
        std::thread::sleep(Duration::from_millis(200));
    }
}
