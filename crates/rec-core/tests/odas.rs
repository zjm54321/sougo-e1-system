use std::io::{ErrorKind, Read, Write};
use std::sync::{Arc, Mutex};

use rec_core::array_dsp::SpatialFrontend;
use rec_core::odas::{OdasConfig, OdasFrontend, FACTORY_CONFIG};

#[test]
fn real_odas_libconfig_has_exact_centered_factory_geometry_and_transport() {
    let config = OdasConfig::parse(FACTORY_CONFIG).unwrap();
    assert_eq!(config.sample_rate_hz, 48000);
    assert_eq!(config.raw_hop_samples, 480);
    assert_eq!(config.separated_hop_samples, 480);
    assert_eq!(config.mics.len(), 8);
    let physical = [
        [92.1, 32.0],
        [46.9, 32.0],
        [0.0, 32.0],
        [0.0, 0.0],
        [46.9, 0.0],
        [92.1, 0.0],
    ];
    for (mic, xy) in config.mics[..6].iter().zip(physical) {
        assert!((mic.position_m[0] * 1000.0 + 46.3333333333333 - xy[0]).abs() < 1e-9);
        assert!((mic.position_m[1] * 1000.0 + 16.0 - xy[1]).abs() < 1e-9);
        assert_eq!(mic.direction, [0.0, 0.0, 1.0]);
        assert_eq!(mic.angle_deg, [180.0, 180.0]);
    }
    for mic in &config.mics[6..] {
        assert_eq!(mic.position_m, [0.0, 0.0, 0.0]); // explicitly unmeasured
        assert_eq!(mic.direction, [1.0, 0.0, 0.0]);
        assert_eq!(mic.angle_deg, [60.0, 120.0]);
    }
    assert_eq!(config.raw_socket.port(), 9002);
    assert_eq!(config.tracked_socket.port(), 9000);
    assert_eq!(config.separated_socket.port(), 9001);
}

#[test]
fn parser_rejects_bad_slot_mapping_rate_and_syntax() {
    for invalid in [
        FACTORY_CONFIG.replace("N_inactive = (150)", "N_inactive = (150,150)"),
        FACTORY_CONFIG.replace("map: (1, 2", "map: (2, 1"),
        FACTORY_CONFIG.replacen("fS = 48000", "fS = 16000", 1),
        FACTORY_CONFIG.replace("direction = (1.0,0.0,0.0)", "direction = (2.0,0.0,0.0)"),
        format!("{FACTORY_CONFIG} broken = (1,"),
    ] {
        assert!(OdasConfig::parse(&invalid).is_err());
    }
}

#[derive(Clone)]
struct NonblockingReader(Arc<Mutex<Vec<u8>>>);
impl Read for NonblockingReader {
    fn read(&mut self, buffer: &mut [u8]) -> std::io::Result<usize> {
        let mut data = self.0.lock().unwrap();
        if data.is_empty() {
            return Err(ErrorKind::WouldBlock.into());
        }
        let count = buffer.len().min(data.len());
        buffer[..count].copy_from_slice(&data[..count]);
        data.drain(..count);
        Ok(count)
    }
}
#[derive(Clone)]
struct RecordingWriter(Arc<Mutex<Vec<u8>>>);
impl Write for RecordingWriter {
    fn write(&mut self, buffer: &[u8]) -> std::io::Result<usize> {
        // Force partial writes to exercise the transport queue.
        let count = buffer.len().min(37);
        self.0.lock().unwrap().extend_from_slice(&buffer[..count]);
        Ok(count)
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

#[test]
fn consumes_fragmented_multiline_sst_and_real_s32_separated_audio() {
    let raw = Arc::new(Mutex::new(Vec::new()));
    let json = Arc::new(Mutex::new(Vec::new()));
    let pcm = Arc::new(Mutex::new(Vec::new()));
    let mut frontend = OdasFrontend::from_io(
        16000,
        Box::new(RecordingWriter(raw.clone())),
        Box::new(NonblockingReader(json.clone())),
        Box::new(NonblockingReader(pcm.clone())),
    )
    .unwrap();
    let input = vec![[0.25_f32; 8]; 160];
    let mut output = vec![0.0; 160];
    json.lock()
        .unwrap()
        .extend_from_slice(b"{\n \"timeStamp\": 1,\n \"src\": [");
    assert_eq!(frontend.process(&input, &mut output).unwrap().doa_conf, 0.0);
    json.lock().unwrap().extend_from_slice(
        b"{\"id\":1,\"tag\":\"\",\"x\":0,\"y\":1,\"z\":0,\"activity\":0.9}]\n}\n",
    );
    let encoded: Vec<u8> = std::iter::repeat(1073741824_i32.to_le_bytes())
        .take(160)
        .flatten()
        .collect();
    pcm.lock().unwrap().extend_from_slice(&encoded[..3]);
    assert_eq!(frontend.process(&input, &mut output).unwrap().doa_deg, 90.0);
    pcm.lock().unwrap().extend_from_slice(&encoded[3..]);
    frontend.process(&input, &mut output).unwrap(); // final priming frame
    let direction = frontend.process(&input, &mut output).unwrap();
    assert_eq!(direction.doa_deg, 90.0);
    assert_eq!(direction.doa_conf, 0.9);
    assert!(output.iter().all(|&value| value == 0.5));
    let raw = raw.lock().unwrap();
    assert_eq!(raw.len(), 4 * 160 * 8 * 4);
    assert_eq!(&raw[..4], &536870912_i32.to_le_bytes());
    drop(raw);
    let error = frontend.process(&input, &mut output).unwrap_err();
    assert!(error.to_string().contains("underrun"));
}
