//! Rockchip RSCE and Android Boot v0 serialization with read-back verification.
use std::collections::BTreeMap;

use anyhow::{ensure, Context, Result};
use sha1::{Digest, Sha1};

use crate::common::{bytes, slice, u32le};

pub const BLOCK: usize = 512;
pub const BOOT_PAGE: usize = 2048;

pub fn pad(data: &mut Vec<u8>, alignment: usize) {
    data.resize(data.len().div_ceil(alignment) * alignment, 0);
}

pub fn pack_resource(entries: &BTreeMap<String, Vec<u8>>) -> Result<Vec<u8>> {
    let count = u32::try_from(entries.len())?;
    let mut header = vec![0u8; BLOCK];
    header[..4].copy_from_slice(b"RSCE");
    header[8..11].copy_from_slice(&[1, 1, 1]);
    header[12..16].copy_from_slice(&count.to_le_bytes());
    let mut table = Vec::new();
    let mut payload = Vec::new();
    let mut block = 1u32.checked_add(count).context("RSCE table overflow")?;
    for (name, content) in entries {
        ensure!(!name.is_empty() && name.len() < 256 && name.is_ascii() && !name.contains('\0'), "invalid RSCE name");
        let mut entry = vec![0u8; BLOCK];
        entry[..4].copy_from_slice(b"ENTR");
        entry[4..4 + name.len()].copy_from_slice(name.as_bytes());
        entry[260..264].copy_from_slice(&block.to_le_bytes());
        entry[264..268].copy_from_slice(&u32::try_from(content.len())?.to_le_bytes());
        table.extend(entry);
        payload.extend(content);
        pad(&mut payload, BLOCK);
        block = block.checked_add(u32::try_from(content.len().div_ceil(BLOCK))?).context("RSCE payload overflow")?;
    }
    header.extend(table);
    header.extend(payload);
    ensure!(unpack_resource(&header)? == *entries, "RSCE read-back mismatch");
    Ok(header)
}

pub fn unpack_resource(data: &[u8]) -> Result<BTreeMap<String, Vec<u8>>> {
    ensure!(bytes::<4>(data, 0)? == *b"RSCE", "invalid RSCE magic");
    ensure!(bytes::<4>(data, 4)? == [0; 4] && bytes::<3>(data, 8)? == [1, 1, 1], "unsupported RSCE version/layout");
    let count = u32le(data, 12)? as usize;
    ensure!(count <= data.len().saturating_div(BLOCK).saturating_sub(1), "truncated RSCE table");
    let table_end = (1 + count) * BLOCK;
    let mut result = BTreeMap::new();
    let mut ranges = Vec::new();
    for index in 0..count {
        let offset = (1 + index) * BLOCK;
        ensure!(bytes::<4>(data, offset)? == *b"ENTR", "invalid RSCE entry magic");
        let encoded = bytes::<256>(data, offset + 4)?;
        let end = encoded.iter().position(|&c| c == 0).context("unterminated RSCE name")?;
        let name = std::str::from_utf8(&encoded[..end])?.to_owned();
        ensure!(!name.is_empty() && name.is_ascii(), "invalid RSCE filename");
        let start = u64::from(u32le(data, offset + 260)?) * BLOCK as u64;
        let size = u64::from(u32le(data, offset + 264)?);
        ensure!(start >= table_end as u64, "RSCE entry overlaps table");
        let end = start.checked_add(size).context("RSCE size overflow")?;
        ensure!(!ranges.iter().any(|&(a, b)| start < b && end > a), "overlapping RSCE payload");
        ranges.push((start, end));
        ensure!(result.insert(name, slice(data, start, size)?.to_vec()).is_none(), "duplicate RSCE entry");
    }
    Ok(result)
}

/// Measured E1 header addresses, 2048-byte pages, RSCE in the second stage.
pub fn pack_boot(kernel: &[u8], ramdisk: &[u8], resource: &[u8]) -> Result<Vec<u8>> {
    unpack_resource(resource)?;
    let mut header = vec![0u8; BOOT_PAGE];
    header[..8].copy_from_slice(b"ANDROID!");
    let fields = [
        u32::try_from(kernel.len())?, 0x10008000,
        u32::try_from(ramdisk.len())?, if ramdisk.is_empty() { 0 } else { 0x11000000 },
        u32::try_from(resource.len())?, 0x10f00000, 0x10000100, BOOT_PAGE as u32, 0, 0,
    ];
    for (i, field) in fields.iter().enumerate() {
        header[8 + i * 4..12 + i * 4].copy_from_slice(&field.to_le_bytes());
    }
    // Android v0 mandates SHA-1 here, even though artifact manifests use SHA-256.
    let mut hash = Sha1::new();
    for content in [kernel, ramdisk, resource] {
        hash.update(content);
        hash.update(u32::try_from(content.len())?.to_le_bytes());
    }
    header[576..596].copy_from_slice(&hash.finalize());
    for content in [kernel, ramdisk, resource] {
        header.extend(content);
        pad(&mut header, BOOT_PAGE);
    }
    verify_boot(&header)?;
    Ok(header)
}

pub fn boot_payloads(data: &[u8]) -> Result<(&[u8], &[u8], &[u8])> {
    ensure!(bytes::<8>(data, 0)? == *b"ANDROID!", "invalid Android boot magic");
    ensure!(u32le(data, 36)? == BOOT_PAGE as u32 && u32le(data, 40)? == 0 && u32le(data, 44)? == 0,
        "unsupported Android boot page/version");
    let kernel_size = u32le(data, 8)? as usize;
    let ramdisk_size = u32le(data, 16)? as usize;
    let second_size = u32le(data, 24)? as usize;
    let ramdisk_offset = BOOT_PAGE + kernel_size.div_ceil(BOOT_PAGE) * BOOT_PAGE;
    let second_offset = ramdisk_offset + ramdisk_size.div_ceil(BOOT_PAGE) * BOOT_PAGE;
    Ok((slice(data, BOOT_PAGE as u64, kernel_size as u64)?,
        slice(data, ramdisk_offset as u64, ramdisk_size as u64)?,
        slice(data, second_offset as u64, second_size as u64)?))
}

pub fn verify_boot(data: &[u8]) -> Result<()> {
    let (kernel, ramdisk, resource) = boot_payloads(data)?;
    let mut digest = Sha1::new();
    for content in [kernel, ramdisk, resource] {
        digest.update(content);
        digest.update(u32::try_from(content.len())?.to_le_bytes());
    }
    ensure!(data.get(576..596) == Some(digest.finalize().as_slice()), "Android boot SHA-1 mismatch");
    unpack_resource(resource)?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rsce_round_trip_preserves_dtb_and_logo() {
        let entries = BTreeMap::from([("rk-kernel.dtb".into(), vec![7; 600]), ("logo.bmp".into(), vec![3; 54])]);
        assert_eq!(unpack_resource(&pack_resource(&entries).unwrap()).unwrap(), entries);
    }
    #[test]
    fn rsce_count_is_c_aligned_at_byte_12() {
        let image = pack_resource(&BTreeMap::from([("dtb".into(), vec![1])])).unwrap();
        assert_eq!(&image[..16], b"RSCE\0\0\0\0\x01\x01\x01\0\x01\0\0\0");
    }
    #[test]
    fn rsce_truncated_payload_is_rejected() {
        let mut image = pack_resource(&BTreeMap::from([("dtb".into(), vec![1; 512])])).unwrap();
        image.pop();
        assert!(unpack_resource(&image).is_err());
    }
    #[test]
    fn android_v0_round_trip_preserves_three_payloads() {
        let resource = pack_resource(&BTreeMap::new()).unwrap();
        let boot = pack_boot(&[1; 3000], &[2; 10], &resource).unwrap();
        assert_eq!(boot_payloads(&boot).unwrap(), (&[1; 3000][..], &[2; 10][..], &resource[..]));
    }
    #[test]
    fn android_v0_header_has_measured_load_addresses() {
        let boot = pack_boot(&[1], &[], &pack_resource(&BTreeMap::new()).unwrap()).unwrap();
        assert_eq!((u32le(&boot, 12).unwrap(), u32le(&boot, 28).unwrap(), u32le(&boot, 32).unwrap()), (0x10008000, 0x10f00000, 0x10000100));
    }
    #[test]
    fn android_v0_corruption_is_rejected() {
        let mut boot = pack_boot(&[1], &[], &pack_resource(&BTreeMap::new()).unwrap()).unwrap();
        boot[BOOT_PAGE] ^= 1;
        assert!(verify_boot(&boot).is_err());
    }
}
