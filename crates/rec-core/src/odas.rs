//! ODAS 2.1 transport: calibrated S32_LE eight-channel input, single-slot
//! separated S32_LE mono audio, and concatenated/multiline SST JSON.
//! Bind all three TCP listeners before starting `odaslive -c CONFIG`.
//! For named pipes, supply nonblocking readers/writer with [`OdasFrontend::from_io`].
//! No subprocess, device capture, archive writes or duplicate calibration here.

use std::collections::{BTreeMap, VecDeque};
use std::io::{ErrorKind, Read, Write};
use std::net::{SocketAddr, TcpListener};
use std::time::{Duration, Instant};

use serde::Deserialize;

use crate::array_dsp::{Direction, SpatialFrontend};
use crate::{Error, Result};

/// Shipped ODAS libconfig text.
pub const FACTORY_CONFIG: &str = include_str!("../config/e1_odas.cfg");

/// ODAS mic geometry, in centered metres. Angle values are ODAS polar half-angles.
#[derive(Debug, Clone, PartialEq)]
pub struct OdasMic {
    /// Phase center; top channels in the shipped file are explicit placeholders.
    pub position_m: [f64; 3],
    /// Unit forward vector.
    pub direction: [f64; 3],
    /// All-pass and no-pass half-angles in degrees.
    pub angle_deg: [f64; 2],
}

/// Validated transport/geometry subset of an actual ODAS libconfig document.
/// The parser accepts the assignments, strings, numbers, groups, lists and `#`
/// or `//` comments used by ODAS configuration files, not invented JSON cfg keys.
#[derive(Debug, Clone)]
pub struct OdasConfig {
    /// Capture and separated stream rate (must match).
    pub sample_rate_hz: u32,
    /// Raw input hop samples.
    pub raw_hop_samples: usize,
    /// Output hop samples.
    pub separated_hop_samples: usize,
    /// Physical channel order, eight microphones.
    pub mics: Vec<OdasMic>,
    /// Core listener for ODAS's input socket.
    pub raw_socket: SocketAddr,
    /// Core listener for ODAS's SST JSON socket.
    pub tracked_socket: SocketAddr,
    /// Core listener for ODAS's SSS PCM socket.
    pub separated_socket: SocketAddr,
}

impl OdasConfig {
    /// Parse and verify the one-source S32_LE heterogeneous-array transport contract.
    pub fn parse(text: &str) -> Result<Self> {
        let root = ConfigParser::new(text).parse()?;
        let raw = root.group("raw")?;
        let sst = root.group("sst")?;
        let sss = root.group("sss")?;
        let separated = sss.group("separated")?;
        let rate = raw.integer("fS")?;
        if ![16000, 48000, 96000].contains(&rate)
            || separated.integer("fS")? != rate
            || raw.integer("nBits")? != 32
            || separated.integer("nBits")? != 32
            || raw.integer("nChannels")? != 8
        {
            return Err(Error::Invalid(
                "ODAS requires matching 16/48/96 kHz S32_LE, raw8ch / separated1ch".into(),
            ));
        }
        let mapping = root.group("mapping")?.list("map")?;
        if mapping.len() != 8
            || mapping
                .iter()
                .enumerate()
                .any(|(i, n)| n.number().ok() != Some((i + 1) as f64))
        {
            return Err(Error::Invalid(
                "ODAS channel mapping must preserve physical channels 0..7 (libconfig 1..8)".into(),
            ));
        }
        if sst.list("N_inactive")?.len() != 1 {
            return Err(Error::Invalid(
                "ODAS adapter requires exactly one tracked/separated slot".into(),
            ));
        }
        if !["dds", "dgss", "dmvdr"].contains(&sss.string("mode_sep")?) {
            return Err(Error::Invalid("unknown ODAS separation mode".into()));
        }
        let tracked = sst.group("tracked")?;
        if tracked.string("format")? != "json" {
            return Err(Error::Invalid("ODAS SST must emit JSON".into()));
        }
        let mics = root
            .group("general")?
            .list("mics")?
            .iter()
            .map(|value| {
                let group = value.object()?;
                let mic = OdasMic {
                    position_m: group.array("mu")?,
                    direction: group.array("direction")?,
                    angle_deg: group.array("angle")?,
                };
                let norm = mic.direction.iter().map(|x| x * x).sum::<f64>();
                if (norm - 1.0).abs() > 1e-6
                    || mic.angle_deg[0] < 0.0
                    || mic.angle_deg[1] > 180.0
                    || mic.angle_deg[0] > mic.angle_deg[1]
                {
                    return Err(Error::Invalid(
                        "ODAS microphone direction/cone is invalid".into(),
                    ));
                }
                Ok(mic)
            })
            .collect::<Result<Vec<_>>>()?;
        if mics.len() != 8 {
            return Err(Error::Invalid(
                "ODAS requires six PDM and two directional microphones".into(),
            ));
        }
        let raw_hop = raw.integer("hopSize")? as usize;
        let separated_hop = separated.integer("hopSize")? as usize;
        if raw_hop == 0
            || separated_hop == 0
            || raw_hop > rate as usize
            || separated_hop > rate as usize
        {
            return Err(Error::Invalid("invalid ODAS hop size".into()));
        }
        Ok(Self {
            sample_rate_hz: rate,
            raw_hop_samples: raw_hop,
            separated_hop_samples: separated_hop,
            mics,
            raw_socket: raw.socket()?,
            tracked_socket: tracked.socket()?,
            separated_socket: separated.socket()?,
        })
    }
}

/// Bind before launching ODAS; each ODAS interface is a TCP client.
pub struct OdasListeners {
    raw: TcpListener,
    tracked: TcpListener,
    separated: TcpListener,
    sample_rate_hz: u32,
}

impl OdasListeners {
    /// Bind isolated loopback ports for an owned recorder/ODAS child pair.
    pub fn bind_ephemeral(config: &mut OdasConfig) -> Result<Self> {
        let raw = TcpListener::bind((config.raw_socket.ip(), 0))?;
        let tracked = TcpListener::bind((config.tracked_socket.ip(), 0))?;
        let separated = TcpListener::bind((config.separated_socket.ip(), 0))?;
        config.raw_socket = raw.local_addr()?;
        config.tracked_socket = tracked.local_addr()?;
        config.separated_socket = separated.local_addr()?;
        Ok(Self {
            raw,
            tracked,
            separated,
            sample_rate_hz: config.sample_rate_hz,
        })
    }

    /// Bind the three explicit addresses from the parsed production configuration.
    pub fn bind(config: &OdasConfig) -> Result<Self> {
        Ok(Self {
            raw: TcpListener::bind(config.raw_socket)?,
            tracked: TcpListener::bind(config.tracked_socket)?,
            separated: TcpListener::bind(config.separated_socket)?,
            sample_rate_hz: config.sample_rate_hz,
        })
    }

    /// Accept ODAS with a bounded startup deadline, then enable nonblocking I/O.
    /// Run ODAS concurrently after `bind`; this call does not spawn it.
    pub fn accept(self, timeout: Duration) -> Result<OdasFrontend> {
        let deadline = Instant::now() + timeout;
        let connect = |listener: TcpListener| -> Result<std::net::TcpStream> {
            listener.set_nonblocking(true)?;
            loop {
                match listener.accept() {
                    Ok((stream, _)) => {
                        stream.set_nonblocking(true)?;
                        stream.set_nodelay(true)?;
                        return Ok(stream);
                    }
                    Err(error) if error.kind() == ErrorKind::WouldBlock => {
                        if Instant::now() >= deadline {
                            return Err(Error::Io(std::io::Error::new(
                                ErrorKind::TimedOut,
                                "ODAS startup connection deadline",
                            )));
                        }
                        std::thread::sleep(Duration::from_millis(2));
                    }
                    Err(error) => return Err(error.into()),
                }
            }
        };
        let raw = connect(self.raw)?;
        let tracked = connect(self.tracked)?;
        let separated = connect(self.separated)?;
        Self::frontend(raw, tracked, separated, self.sample_rate_hz)
    }

    fn frontend(
        raw: std::net::TcpStream,
        tracked: std::net::TcpStream,
        separated: std::net::TcpStream,
        rate: u32,
    ) -> Result<OdasFrontend> {
        OdasFrontend::from_io(rate, Box::new(raw), Box::new(tracked), Box::new(separated))
    }
}

/// A real separated-audio frontend with bounded nonblocking transport buffers.
/// It primes exactly 30 ms of silence; thereafter missing audio is an explicit
/// underrun, never a silent substitution with delay-and-sum or stale samples.
pub struct OdasFrontend {
    rate: u32,
    raw: Box<dyn Write + Send>,
    tracked: Box<dyn Read + Send>,
    separated: Box<dyn Read + Send>,
    outgoing: VecDeque<u8>,
    json: Vec<u8>,
    pcm: Vec<u8>,
    samples: VecDeque<f32>,
    last_direction: Direction,
    last_track_at: Option<Instant>,
    last_timestamp: Option<u64>,
}

impl OdasFrontend {
    /// Provide already-open NONBLOCKING sockets or named pipes, ordered input,
    /// tracked JSON, separated mono S32_LE. Caller must arrange ODAS endpoints.
    pub fn from_io(
        sample_rate_hz: u32,
        raw: Box<dyn Write + Send>,
        tracked: Box<dyn Read + Send>,
        separated: Box<dyn Read + Send>,
    ) -> Result<Self> {
        if ![16000, 48000, 96000].contains(&sample_rate_hz) {
            return Err(Error::Invalid("unsupported ODAS transport rate".into()));
        }
        Ok(Self {
            rate: sample_rate_hz,
            raw,
            tracked,
            separated,
            outgoing: VecDeque::new(),
            json: Vec::new(),
            pcm: Vec::new(),
            samples: std::iter::repeat(0.0)
                .take(sample_rate_hz as usize * 3 / 100)
                .collect(),
            last_direction: Direction::default(),
            last_track_at: None,
            last_timestamp: None,
        })
    }

    fn pump(&mut self) -> Result<()> {
        while !self.outgoing.is_empty() {
            let (head, _) = self.outgoing.as_slices();
            match self.raw.write(head) {
                Ok(0) => {
                    return Err(Error::Io(std::io::Error::new(
                        ErrorKind::WriteZero,
                        "ODAS raw input disconnected",
                    )))
                }
                Ok(count) => {
                    self.outgoing.drain(..count);
                }
                Err(error) if error.kind() == ErrorKind::WouldBlock => break,
                Err(error) if error.kind() == ErrorKind::Interrupted => continue,
                Err(error) => return Err(error.into()),
            }
        }
        read_available(&mut *self.tracked, &mut self.json, 64 * 1024, "SST JSON")?;
        let mut consumed = 0;
        {
            let mut stream =
                serde_json::Deserializer::from_slice(&self.json).into_iter::<TrackMessage>();
            while let Some(message) = stream.next() {
                match message {
                    Ok(message) => {
                        if message.src.len() != 1 {
                            return Err(Error::Invalid(
                                "ODAS SST slot count differs from mono SSS contract".into(),
                            ));
                        }
                        if self
                            .last_timestamp
                            .is_some_and(|last| message.time_stamp < last)
                        {
                            return Err(Error::Corrupt(
                                "ODAS SST timestamp moved backwards".into(),
                            ));
                        }
                        self.last_timestamp = Some(message.time_stamp);
                        self.last_direction = message.direction()?;
                        self.last_track_at = Some(Instant::now());
                        consumed = stream.byte_offset();
                    }
                    Err(error) if error.is_eof() => break,
                    Err(error) => return Err(error.into()),
                }
            }
        }
        self.json.drain(..consumed);
        let max_audio = self.rate as usize / 5;
        read_available(
            &mut *self.separated,
            &mut self.pcm,
            max_audio * 4,
            "SSS audio",
        )?;
        let complete = self.pcm.len() / 4 * 4;
        for bytes in self.pcm[..complete].chunks_exact(4) {
            let value = i32::from_le_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]);
            self.samples.push_back(value as f32 / 2147483648.0);
        }
        self.pcm.drain(..complete);
        if self.samples.len() > max_audio {
            return Err(Error::Invalid(
                "ODAS separated audio exceeded 200 ms bounded queue".into(),
            ));
        }
        Ok(())
    }
}

impl SpatialFrontend for OdasFrontend {
    fn process(&mut self, calibrated: &[[f32; 8]], output: &mut [f32]) -> Result<Direction> {
        if calibrated.len() != self.rate as usize / 100
            || output.len() != calibrated.len()
            || calibrated.iter().flatten().any(|v| !v.is_finite())
        {
            return Err(Error::Invalid(
                "ODAS requires one finite calibrated eight-channel 10 ms frame".into(),
            ));
        }
        self.pump()?;
        for &sample in calibrated.iter().flatten() {
            let pcm = (f64::from(sample.clamp(-1.0, 1.0)) * 2147483648.0)
                .clamp(i32::MIN as f64, i32::MAX as f64) as i32;
            self.outgoing.extend(pcm.to_le_bytes());
        }
        if self.outgoing.len() > self.rate as usize / 5 * 8 * 4 {
            return Err(Error::Invalid(
                "ODAS raw input exceeded 200 ms bounded queue".into(),
            ));
        }
        self.pump()?;
        if self.samples.len() < output.len() {
            return Err(Error::Io(std::io::Error::new(
                ErrorKind::WouldBlock,
                "ODAS separated audio underrun after 30 ms priming; service ODAS in realtime",
            )));
        }
        for sample in output {
            *sample = self
                .samples
                .pop_front()
                .expect("checked output queue length");
        }
        if self
            .last_track_at
            .is_none_or(|last| last.elapsed() > Duration::from_millis(500))
        {
            return Ok(Direction::default());
        }
        Ok(self.last_direction)
    }
}

fn read_available(
    reader: &mut dyn Read,
    buffer: &mut Vec<u8>,
    limit: usize,
    name: &str,
) -> Result<()> {
    let mut scratch = [0_u8; 4096];
    // Budget each callback even if the producer never stops writing.
    for _ in 0..32 {
        match reader.read(&mut scratch) {
            Ok(0) => {
                return Err(Error::Io(std::io::Error::new(
                    ErrorKind::UnexpectedEof,
                    format!("ODAS {name} disconnected"),
                )))
            }
            Ok(count) => {
                if buffer.len() + count > limit {
                    return Err(Error::Invalid(format!(
                        "ODAS {name} exceeded bounded input buffer"
                    )));
                }
                buffer.extend_from_slice(&scratch[..count]);
            }
            Err(error) if error.kind() == ErrorKind::WouldBlock => break,
            Err(error) if error.kind() == ErrorKind::Interrupted => continue,
            Err(error) => return Err(error.into()),
        }
    }
    Ok(())
}

#[derive(Deserialize)]
struct TrackMessage {
    #[serde(rename = "timeStamp")]
    time_stamp: u64,
    src: Vec<Track>,
}

#[derive(Deserialize)]
struct Track {
    id: u64,
    x: f32,
    y: f32,
    z: f32,
    activity: f32,
}

impl TrackMessage {
    fn direction(&self) -> Result<Direction> {
        let Some(track) = self.src.first() else {
            return Ok(Direction::default());
        };
        if [track.x, track.y, track.z, track.activity]
            .iter()
            .any(|v| !v.is_finite())
            || !(0.0..=1.0).contains(&track.activity)
        {
            return Err(Error::Corrupt(
                "ODAS SST contains invalid direction/activity".into(),
            ));
        }
        if track.id == 0 || track.x.hypot(track.y).hypot(track.z) < 1e-6 {
            return Ok(Direction::default());
        }
        Ok(Direction {
            doa_deg: track.y.atan2(track.x).to_degrees().rem_euclid(360.0),
            doa_conf: track.activity,
        })
    }
}

#[derive(Debug)]
enum Value {
    Number(f64),
    String(String),
    List(Vec<Value>),
    Object(Group),
}
type Group = BTreeMap<String, Value>;

impl Value {
    fn number(&self) -> Result<f64> {
        match self {
            Self::Number(v) => Ok(*v),
            _ => Err(Error::Invalid("ODAS cfg expected number".into())),
        }
    }
    fn object(&self) -> Result<&Group> {
        match self {
            Self::Object(v) => Ok(v),
            _ => Err(Error::Invalid("ODAS cfg expected group".into())),
        }
    }
}

trait GroupAccess {
    fn value(&self, key: &str) -> Result<&Value>;
    fn group(&self, key: &str) -> Result<&Group> {
        self.value(key)?.object()
    }
    fn list(&self, key: &str) -> Result<&[Value]> {
        match self.value(key)? {
            Value::List(v) => Ok(v),
            _ => Err(Error::Invalid(format!("ODAS cfg `{key}` expected list"))),
        }
    }
    fn string(&self, key: &str) -> Result<&str> {
        match self.value(key)? {
            Value::String(v) => Ok(v),
            _ => Err(Error::Invalid(format!("ODAS cfg `{key}` expected string"))),
        }
    }
    fn integer(&self, key: &str) -> Result<u32> {
        let v = self.value(key)?.number()?;
        if v < 0.0 || v > u32::MAX as f64 || v.fract() != 0.0 {
            return Err(Error::Invalid(format!(
                "ODAS cfg `{key}` expected unsigned integer"
            )));
        }
        Ok(v as u32)
    }
    fn array<const N: usize>(&self, key: &str) -> Result<[f64; N]> {
        let values = self.list(key)?;
        if values.len() != N {
            return Err(Error::Invalid(format!(
                "ODAS cfg `{key}` requires {N} values"
            )));
        }
        let mut array = [0.0; N];
        for (out, value) in array.iter_mut().zip(values) {
            *out = value.number()?;
        }
        Ok(array)
    }
    fn socket(&self) -> Result<SocketAddr> {
        let interface = self.group("interface")?;
        if interface.string("type")? != "socket" {
            return Err(Error::Invalid(
                "OdasConfig::parse requires socket interfaces; use from_io for pipes".into(),
            ));
        }
        let port = interface.integer("port")?;
        if port == 0 || port > u16::MAX as u32 {
            return Err(Error::Invalid("ODAS cfg invalid socket port".into()));
        }
        format!("{}:{port}", interface.string("ip")?)
            .parse()
            .map_err(|error| Error::Invalid(format!("ODAS cfg socket: {error}")))
    }
}

impl GroupAccess for Group {
    fn value(&self, key: &str) -> Result<&Value> {
        self.get(key)
            .ok_or_else(|| Error::Invalid(format!("ODAS cfg missing `{key}`")))
    }
}

struct ConfigParser<'a> {
    text: &'a [u8],
    offset: usize,
}
impl<'a> ConfigParser<'a> {
    fn new(text: &'a str) -> Self {
        Self {
            text: text.as_bytes(),
            offset: 0,
        }
    }
    fn error(&self) -> Error {
        Error::Invalid(format!(
            "ODAS libconfig syntax error at byte {}",
            self.offset
        ))
    }
    fn skip(&mut self) {
        loop {
            while self
                .text
                .get(self.offset)
                .is_some_and(u8::is_ascii_whitespace)
            {
                self.offset += 1;
            }
            if self.text.get(self.offset) == Some(&b'#')
                || self.text.get(self.offset..self.offset + 2) == Some(b"//")
            {
                while self.text.get(self.offset).is_some_and(|c| *c != b'\n') {
                    self.offset += 1;
                }
            } else {
                break;
            }
        }
    }
    fn take(&mut self, byte: u8) -> bool {
        self.skip();
        if self.text.get(self.offset) == Some(&byte) {
            self.offset += 1;
            true
        } else {
            false
        }
    }
    fn parse(mut self) -> Result<Group> {
        let group = self.group(false, 0)?;
        self.skip();
        if self.offset != self.text.len() {
            return Err(self.error());
        }
        Ok(group)
    }
    fn group(&mut self, nested: bool, depth: usize) -> Result<Group> {
        let mut result = Group::new();
        loop {
            self.skip();
            if nested && self.take(b'}') {
                break;
            }
            if self.offset == self.text.len() {
                if nested {
                    return Err(self.error());
                }
                break;
            }
            let start = self.offset;
            while self
                .text
                .get(self.offset)
                .is_some_and(|c| c.is_ascii_alphanumeric() || *c == b'_')
            {
                self.offset += 1;
            }
            if start == self.offset {
                return Err(self.error());
            }
            let key = std::str::from_utf8(&self.text[start..self.offset])
                .map_err(|_| self.error())?
                .to_owned();
            if !self.take(b'=') && !self.take(b':') {
                return Err(self.error());
            }
            let value = self.value(depth + 1)?;
            if result.insert(key, value).is_some() {
                return Err(self.error());
            }
            // ODAS's own examples allow group terminators without a semicolon.
            self.take(b';');
        }
        Ok(result)
    }
    fn value(&mut self, depth: usize) -> Result<Value> {
        if depth > 32 {
            return Err(self.error());
        }
        self.skip();
        if self.take(b'{') {
            return Ok(Value::Object(self.group(true, depth)?));
        }
        if self.take(b'(') || self.take(b'[') {
            let closing = if self.text[self.offset - 1] == b'(' {
                b')'
            } else {
                b']'
            };
            let mut values = Vec::new();
            if self.take(closing) {
                return Ok(Value::List(values));
            }
            loop {
                values.push(self.value(depth + 1)?);
                if self.take(closing) {
                    break;
                }
                if !self.take(b',') {
                    return Err(self.error());
                }
            }
            return Ok(Value::List(values));
        }
        if self.take(b'"') {
            let mut value = String::new();
            loop {
                let byte = *self.text.get(self.offset).ok_or_else(|| self.error())?;
                self.offset += 1;
                match byte {
                    b'"' => break,
                    b'\\' => {
                        let escaped = *self.text.get(self.offset).ok_or_else(|| self.error())?;
                        self.offset += 1;
                        value.push(match escaped {
                            b'n' => '\n',
                            b't' => '\t',
                            b'"' => '"',
                            b'\\' => '\\',
                            _ => return Err(self.error()),
                        });
                    }
                    32..=126 => value.push(byte as char),
                    _ => return Err(self.error()),
                }
            }
            return Ok(Value::String(value));
        }
        let start = self.offset;
        while self
            .text
            .get(self.offset)
            .is_some_and(|c| c.is_ascii_digit() || b"+-.eE".contains(c))
        {
            self.offset += 1;
        }
        let number: f64 = std::str::from_utf8(&self.text[start..self.offset])
            .map_err(|_| self.error())?
            .parse()
            .map_err(|_| self.error())?;
        if !number.is_finite() {
            return Err(self.error());
        }
        Ok(Value::Number(number))
    }
}
