//! Rockchip legacy LOADER containers and IDB SPL sector manifests.
use anyhow::{ensure, Context, Result};
use sha2::{Digest, Sha256};

use crate::common::{bytes, u32le};

const COPY_BYTES: usize = 1024 * 1024;
const HEADER_BYTES: usize = 2048;
const LOAD_ADDR: u32 = 0x00600000;

// Rockchip uses a non-reflected CRC with this polynomial, initial zero,
// and no final XOR. It is not the GPT/environment IEEE CRC32.
fn rk_crc32(data: &[u8]) -> u32 {
    let mut crc = 0u32;
    for &byte in data {
        crc ^= u32::from(byte) << 24;
        for _ in 0..8 {
            crc = (crc << 1) ^ if crc & 0x80000000 != 0 { 0x04c10db7 } else { 0 };
        }
    }
    crc
}

fn js_hash(data: &[u8]) -> u32 {
    data.iter().fold(0x47c6a7e6u32, |hash, &byte| {
        hash ^ (hash << 5).wrapping_add(u32::from(byte)).wrapping_add(hash >> 2)
    })
}

fn legacy_hash(payload: &[u8]) -> Vec<u8> {
    let mut hash = Sha256::new();
    hash.update(payload);
    hash.update(LOAD_ADDR.to_le_bytes());
    hash.update((payload.len() as u32).to_le_bytes());
    hash.update(32u32.to_le_bytes());
    hash.finalize().to_vec()
}

/// Match Rockchip loaderimage --pack --uboot --size 1024 2, version zero.
pub fn pack_legacy(payload: &[u8]) -> Result<Vec<u8>> {
    ensure!(!payload.is_empty() && payload.len() <= COPY_BYTES - HEADER_BYTES,
        "U-Boot exceeds the legacy 1 MiB copy (including 2048-byte header)");
    let size = payload.len().div_ceil(4) * 4;
    let mut copy = vec![0u8; COPY_BYTES];
    copy[HEADER_BYTES..HEADER_BYTES + payload.len()].copy_from_slice(payload);
    let data = &copy[HEADER_BYTES..HEADER_BYTES + size];
    let crc = rk_crc32(data);
    let js = js_hash(data);
    let hash = legacy_hash(data);
    copy[..8].copy_from_slice(b"LOADER  ");
    copy[16..20].copy_from_slice(&LOAD_ADDR.to_le_bytes());
    copy[20..24].copy_from_slice(&(size as u32).to_le_bytes());
    copy[24..28].copy_from_slice(&crc.to_le_bytes());
    copy[28..32].copy_from_slice(&32u32.to_le_bytes());
    copy[32..64].copy_from_slice(&hash);
    copy[64..68].copy_from_slice(&js.to_le_bytes());
    let mut image = copy.clone();
    image.extend(copy);
    verify_legacy(&image)?;
    Ok(image)
}

pub fn verify_legacy(image: &[u8]) -> Result<()> {
    ensure!(image.len() == 2 * COPY_BYTES && image[..COPY_BYTES] == image[COPY_BYTES..],
        "legacy LOADER must contain two identical 1 MiB copies");
    ensure!(image.starts_with(b"LOADER  ") && u32le(image, 8)? == 0
        && u32le(image, 16)? == LOAD_ADDR && u32le(image, 28)? == 32,
        "invalid legacy LOADER header");
    let size = u32le(image, 20)? as usize;
    ensure!(size > 0 && size % 4 == 0 && size <= COPY_BYTES - HEADER_BYTES,
        "invalid legacy LOADER payload size");
    let payload = &image[HEADER_BYTES..HEADER_BYTES + size];
    ensure!(u32le(image, 24)? == rk_crc32(payload), "legacy Rockchip CRC32 mismatch");
    ensure!(bytes::<32>(image, 32)?.as_slice() == legacy_hash(payload), "legacy SHA-256 mismatch");
    ensure!(u32le(image, 64)? == js_hash(payload), "legacy JS hash mismatch");
    Ok(())
}

fn rc4(data: &mut [u8]) {
    let key: [u8; 16] = [0x7c, 0x4e, 0x03, 0x04, 0x55, 0x05, 0x09, 0x07,
        0x2d, 0x2c, 0x7b, 0x38, 0x17, 0x0d, 0x17, 0x11];
    let mut state = [0u8; 256];
    for (i, value) in state.iter_mut().enumerate() { *value = i as u8; }
    let mut j = 0usize;
    for i in 0..256 {
        j = (j + usize::from(state[i]) + usize::from(key[i % 16])) & 255;
        state.swap(i, j);
    }
    let mut i = 0;
    j = 0;
    for value in data {
        i = (i + 1) & 255;
        j = (j + usize::from(state[i])) & 255;
        state.swap(i, j);
        *value ^= state[(usize::from(state[i]) + usize::from(state[j])) & 255];
    }
}

/// Verify mkimage's RK3308 rksd output and hash exactly the SPL sectors that
/// E1Flasher compares against eMMC (including 2 KiB-alignment padding).
pub fn idb_manifest(image: &[u8], spl: &[u8]) -> Result<serde_json::Value> {
    let mut header = bytes::<512>(image, 0)?;
    rc4(&mut header);
    ensure!(u32le(&header, 0)? == 0x0ff0aa55 && u32le(&header, 8)? == 1,
        "expected RK3308 v1 IDB with unencrypted payload");
    let field = |offset| -> Result<usize> {
        Ok(usize::from(u16::from_le_bytes(bytes::<2>(&header, offset)?)))
    };
    ensure!(field(12)? == 4, "IDB init must start at sector 4");
    let init = field(506)?;
    let total = field(508)?;
    ensure!(init > 0 && total > init, "IDB has no DDR/SPL pair");
    let start = (4 + init) * 512;
    let sectors = total - init;
    let raw = image.get(start..start + sectors * 512).context("truncated IDB SPL")?;
    ensure!(!spl.is_empty() && raw.starts_with(spl) && raw[spl.len()..].iter().all(|&b| b == 0),
        "IDB SPL differs from u-boot-spl.bin or has nonzero padding");
    ensure!(64 + image.len().div_ceil(512) <= 0x2000, "IDB exceeds protected loader region");
    Ok(serde_json::json!({
        "idb_start_lba": 64, "spl_start_lba": 64 + 4 + init,
        "spl_sectors": sectors, "spl_sha256": format!("{:x}", Sha256::digest(spl)),
        "spl_raw_sector_sha256": format!("{:x}", Sha256::digest(raw)),
        "idbloader_sha256": format!("{:x}", Sha256::digest(image))
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn legacy_has_two_copies_and_four_byte_aligned_payload() {
        let image = pack_legacy(&[1, 2, 3, 4, 5]).unwrap();
        assert_eq!(u32le(&image, 20).unwrap(), 8);
        verify_legacy(&image).unwrap();
    }

    #[test]
    fn rockchip_crc_matches_vendor_table_vector() {
        assert_eq!(rk_crc32(&[1]), 0x04c10db7);
    }

    #[test]
    fn legacy_rejects_corrupted_payload_even_in_matching_copies() {
        let mut image = pack_legacy(&[1, 2, 3, 4]).unwrap();
        image[HEADER_BYTES] ^= 1;
        image[COPY_BYTES + HEADER_BYTES] ^= 1;
        assert!(verify_legacy(&image).is_err());
    }

    #[test]
    fn legacy_rejects_payload_that_cannot_fit_header() {
        assert!(pack_legacy(&vec![0; COPY_BYTES - HEADER_BYTES + 1]).is_err());
    }

    #[test]
    fn idb_manifest_hashes_padded_spl_sectors() {
        let mut image = vec![0u8; 2048 + 2048 + 2048];
        image[..4].copy_from_slice(&0x0ff0aa55u32.to_le_bytes());
        image[8..12].copy_from_slice(&1u32.to_le_bytes());
        image[12..14].copy_from_slice(&4u16.to_le_bytes());
        image[506..508].copy_from_slice(&4u16.to_le_bytes());
        image[508..510].copy_from_slice(&8u16.to_le_bytes());
        image[4096..4100].copy_from_slice(&[1, 2, 3, 4]);
        rc4(&mut image[..512]);
        let manifest = idb_manifest(&image, &[1, 2, 3, 4]).unwrap();
        assert_eq!(manifest["spl_start_lba"], 72);
        assert_eq!(manifest["spl_sectors"], 4);
        assert_eq!(manifest["spl_raw_sector_sha256"],
            format!("{:x}", Sha256::digest(&image[4096..])));
    }
}
