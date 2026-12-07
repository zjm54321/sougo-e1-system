//! Bounded little-endian ELF64 readers for BL31, U-Boot environments and musl closure.
use anyhow::{ensure, Context, Result};

use crate::common::{bytes, slice, u32le, u64le};

#[derive(Debug)]
pub struct Segment {
    pub address: u64,
    pub data: Vec<u8>,
}

fn validate(data: &[u8]) -> Result<()> {
    ensure!(bytes::<6>(data, 0)? == *b"\x7fELF\x02\x01", "expected little-endian ELF64");
    ensure!(u16::from_le_bytes(bytes(data, 18)?) == 183, "expected AArch64 ELF");
    Ok(())
}

fn program_headers(data: &[u8]) -> Result<Vec<&[u8]>> {
    validate(data)?;
    let offset = u64le(data, 32)?;
    let size = u16::from_le_bytes(bytes(data, 54)?) as u64;
    let count = u16::from_le_bytes(bytes(data, 56)?) as u64;
    ensure!(size >= 56, "invalid ELF program-header size");
    (0..count).map(|i| slice(data, offset.checked_add(i * size).context("ELF program-header offset overflow")?, size)).collect()
}

pub fn load_segments(data: &[u8]) -> Result<Vec<Segment>> {
    let mut result = Vec::new();
    for header in program_headers(data)? {
        if u32le(header, 0)? == 1 && u64le(header, 32)? > 0 {
            let address = u64le(header, 24)?;
            let content = slice(data, u64le(header, 8)?, u64le(header, 32)?)?;
            result.push(Segment { address, data: content.to_vec() });
        }
    }
    ensure!(!result.is_empty(), "BL31 has no nonempty ELF PT_LOAD segments");
    Ok(result)
}

pub fn symbol(data: &[u8], wanted: &str) -> Result<Vec<u8>> {
    validate(data)?;
    let offset = u64le(data, 40)?;
    let size = u16::from_le_bytes(bytes(data, 58)?) as u64;
    let count = u16::from_le_bytes(bytes(data, 60)?) as u64;
    ensure!(size >= 64, "invalid ELF section-header size");
    let sections: Vec<_> = (0..count).map(|i| slice(data, offset.checked_add(i * size).context("ELF section-header offset overflow")?, size)).collect::<Result<_>>()?;
    for section in &sections {
        if u32le(section, 4)? != 2 { continue; }
        let strings = sections.get(u32le(section, 40)? as usize).context("ELF string-table index out of range")?;
        let strings = slice(data, u64le(strings, 24)?, u64le(strings, 32)?)?;
        let entries = slice(data, u64le(section, 24)?, u64le(section, 32)?)?;
        let stride = usize::try_from(u64le(section, 56)?)?;
        ensure!(stride >= 24 && entries.len() % stride == 0, "invalid ELF symbol-table stride");
        for entry in entries.chunks_exact(stride) {
            let name = cstring(strings, u32le(entry, 0)? as usize)?;
            if name != wanted { continue; }
            let source = sections.get(u16::from_le_bytes(bytes(entry, 6)?) as usize).context("ELF symbol section out of range")?;
            let relative = u64le(entry, 8)?.checked_sub(u64le(source, 16)?).context("ELF symbol below section")?;
            return Ok(slice(data, u64le(source, 24)?.checked_add(relative).context("ELF symbol offset overflow")?, u64le(entry, 16)?)?.to_vec());
        }
    }
    anyhow::bail!("U-Boot ELF is missing {wanted}");
}

fn cstring(data: &[u8], offset: usize) -> Result<&str> {
    let tail = data.get(offset..).context("string-table offset out of range")?;
    let end = tail.iter().position(|&c| c == 0).context("unterminated ELF string")?;
    Ok(std::str::from_utf8(&tail[..end])?)
}

pub fn dependencies(data: &[u8]) -> Result<Vec<String>> {
    let headers = program_headers(data)?;
    let mut dynamic = None;
    for h in &headers {
        if u32le(h, 0)? == 2 {
            dynamic = Some(slice(data, u64le(h, 8)?, u64le(h, 32)?)?);
        }
        if u32le(h, 0)? == 3 {
            let interpreter = slice(data, u64le(h, 8)?, u64le(h, 32)?)?;
            ensure!(cstring(interpreter, 0)? == "/lib/ld-musl-aarch64.so.1", "target ELF does not use Alpine aarch64 musl");
        }
    }
    let Some(dynamic) = dynamic else { return Ok(Vec::new()); };
    ensure!(dynamic.len() % 16 == 0, "truncated ELF dynamic table");
    let mut needed = Vec::new();
    let mut strtab = None;
    for record in dynamic.chunks_exact(16) {
        match u64le(record, 0)? {
            0 => break,
            1 => needed.push(u64le(record, 8)? as usize),
            5 => strtab = Some(u64le(record, 8)?),
            _ => {}
        }
    }
    if needed.is_empty() { return Ok(Vec::new()); }
    let address = strtab.context("ELF dynamic string table missing")?;
    for h in headers {
        if u32le(h, 0)? != 1 { continue; }
        let base = u64le(h, 16)?;
        let size = u64le(h, 32)?;
        if address >= base && address - base < size {
            let table = slice(data, u64le(h, 8)? + address - base, size - (address - base))?;
            return needed.into_iter().map(|offset| {
                let name = cstring(table, offset)?;
                ensure!(name != "libc.so.6" && !name.contains('/'), "non-musl or unsafe target dependency: {name}");
                Ok(name.to_owned())
            }).collect();
        }
    }
    anyhow::bail!("ELF dynamic string table is outside load segments");
}
