// SPDX-License-Identifier: Apache-2.0
#![no_std]
#![deny(unsafe_op_in_unsafe_fn)]

use canokey_ffi::entry::{FirmwareProvider, Provider, Staging};
use canokey_platform_api::{
    BackendTypes, Device, MemoryBackend, Platform, Record, Storage, StorageError,
};
use core::panic::PanicInfo;

const PKE_BYTES: usize = 48 * 64;

unsafe extern "C" {
    fn storage_mount() -> i32;
    fn storage_format() -> i32;
    fn board_provision_attestation() -> i32;
    fn platform_config_page_read(off: usize, buf: *mut u8, len: usize) -> i32;
    fn platform_config_page_write(page: *const u8, len: usize) -> i32;
    fn record_size(id: u8) -> i32;
    fn record_sizes(first: u8, sizes: *mut u32, count: usize) -> i32;
    fn record_read(id: u8, offset: u32, out: *mut u8, len: usize) -> i32;
    fn record_replace(id: u8, data: *const u8, len: usize) -> i32;
    fn record_replace_at(id: u8, offset: u32, data: *const u8, len: usize) -> i32;
    fn record_remove(id: u8) -> i32;
    fn record_rename(from: u8, to: u8) -> i32;
    fn record_usage(used: *mut u32, total: *mut u32) -> i32;
    fn record_stage_begin() -> i32;
    fn record_stage_append(data: *const u8, len: usize) -> i32;
    fn record_stage_commit(id: u8) -> i32;
    fn record_stage_abort();
    fn board_now() -> u32;
    fn board_uptime_ms() -> u32;
    fn board_touched() -> u8;
    fn board_sample_presence();
    fn board_led(on: u8);
    fn board_wink();
    fn board_configuration_changed(flags: u32);
    fn board_serial(out: *mut u8);
    fn board_information(kind: u8, out: *mut u8, capacity: usize) -> usize;
    fn board_fail_code(code: u32) -> !;
}

#[panic_handler]
fn panic(_: &PanicInfo) -> ! {
    unsafe { board_fail_code(8) }
}

struct Records;
struct Clock;
struct Scratch;

static mut PKE: [u8; PKE_BYTES] = [0; PKE_BYTES];
static mut PKE_OWNER: u8 = 0;
static mut PKE_OPEN: bool = false;
static mut WINK: canokey_platform_api::Wink = canokey_platform_api::Wink::new();

struct RpProvider;

impl Provider for RpProvider {
    type Backends = BackendTypes<Records, canokey_crypto_backend::CryptoBackend, Clock, MemoryBackend>;
    type Staging = Scratch;

    fn with_platform<T>(run: impl FnOnce(&mut Platform<'_, Self::Backends>) -> T) -> T {
        let mut crypto = unsafe { canokey_crypto_backend::CryptoBackend::new() };
        run(&mut Platform::new(
            &mut Records,
            &mut crypto,
            &mut Clock,
            &MemoryBackend,
        ))
    }
}

impl FirmwareProvider for RpProvider {
    unsafe fn storage_mount() -> Result<(), StorageError> {
        match unsafe { storage_mount() } {
            0 => {
                provision_serial();
                // Rust 4 makeCredential needs a stored P-384 key and certificate.
                if unsafe { board_provision_attestation() } == 0 {
                    Ok(())
                } else {
                    Err(StorageError::Unavailable)
                }
            }
            1 => Err(StorageError::Missing),
            _ => Err(StorageError::Unavailable),
        }
    }

    unsafe fn storage_format() -> Result<(), StorageError> {
        if unsafe { storage_format() } == 0 {
            Ok(())
        } else {
            Err(StorageError::Unavailable)
        }
    }

    unsafe fn sample_presence() {
        unsafe { board_sample_presence() };
        let now = unsafe { board_now() };
        if let Some(on) = unsafe { (*core::ptr::addr_of_mut!(WINK)).sample(now) } {
            unsafe { board_led(u8::from(on)) };
        }
    }
}

const CONFIG_PAGE_BYTES: usize = 512;
const CONFIG_MAGIC_OFFSET: usize = 4;
const CONFIG_FLAGS_OFFSET: usize = 12;
const CONFIG_SERIAL_OFFSET: usize = 16;
const CONFIG_CRC_OFFSET: usize = CONFIG_PAGE_BYTES - 4;
const CONFIG_SERIAL_VALID: u32 = 1 << 5;
const CONFIG_CRC_POLYNOMIAL: u32 = 0xedb8_8320;

fn config_crc(bytes: &[u8]) -> u32 {
    let mut crc = 0xffff_ffff;
    for &byte in bytes {
        crc ^= u32::from(byte);
        for _ in 0..8 {
            crc = (crc >> 1) ^ (CONFIG_CRC_POLYNOMIAL & 0u32.wrapping_sub(crc & 1));
        }
    }
    crc
}

fn provision_serial() {
    let mut page = [0u8; CONFIG_PAGE_BYTES];
    if Records.config_read(0, &mut page).is_err() {
        return;
    }
    let stored_crc = u32::from_ne_bytes(page[CONFIG_CRC_OFFSET..].try_into().unwrap());
    if stored_crc != config_crc(&page[CONFIG_MAGIC_OFFSET..CONFIG_CRC_OFFSET]) {
        return;
    }
    let flags = u32::from_ne_bytes(
        page[CONFIG_FLAGS_OFFSET..CONFIG_SERIAL_OFFSET]
            .try_into()
            .unwrap(),
    );
    if flags & CONFIG_SERIAL_VALID != 0 {
        return;
    }
    let mut serial = [0u8; 4];
    unsafe { board_serial(serial.as_mut_ptr()) };
    page[CONFIG_SERIAL_OFFSET..CONFIG_SERIAL_OFFSET + 4].copy_from_slice(&serial);
    page[CONFIG_FLAGS_OFFSET..CONFIG_SERIAL_OFFSET]
        .copy_from_slice(&(flags | CONFIG_SERIAL_VALID).to_ne_bytes());
    let crc = config_crc(&page[CONFIG_MAGIC_OFFSET..CONFIG_CRC_OFFSET]);
    page[CONFIG_CRC_OFFSET..].copy_from_slice(&crc.to_ne_bytes());
    let _ = Records.config_write(page.as_slice().try_into().unwrap());
}

fn map_read(n: i32, expected: Option<usize>) -> Result<usize, StorageError> {
    match (n, expected) {
        (-1, None) => Err(StorageError::Missing),
        (n, Some(want)) if n == want as i32 => Ok(want),
        (n, None) if n >= 0 => Ok(n as usize),
        (-4, _) => Err(StorageError::NoSpace),
        _ => Err(StorageError::Unavailable),
    }
}

impl Storage for Records {
    fn load(&mut self, record: Record, out: &mut [u8]) -> Result<usize, StorageError> {
        map_read(
            unsafe { record_read(record.id(), 0, out.as_mut_ptr(), out.len()) },
            None,
        )
    }

    fn replace(&mut self, record: Record, bytes: &[u8]) -> Result<(), StorageError> {
        map_read(
            unsafe { record_replace(record.id(), bytes.as_ptr(), bytes.len()) },
            Some(bytes.len()),
        )
        .map(|_| ())
        .map_err(|err| {
            if err == StorageError::NoSpace {
                err
            } else {
                StorageError::Uncertain
            }
        })
    }

    fn size(&mut self, record: Record) -> Result<u32, StorageError> {
        match unsafe { record_size(record.id()) } {
            -1 => Err(StorageError::Missing),
            n if n >= 0 => Ok(n as u32),
            _ => Err(StorageError::Unavailable),
        }
    }

    fn record_sizes(&mut self, first: u8, sizes: &mut [u32]) -> Result<(), StorageError> {
        sizes.fill(canokey_platform_api::RECORD_ABSENT);
        if sizes.is_empty() {
            return Ok(());
        }
        if unsafe { record_sizes(first, sizes.as_mut_ptr(), sizes.len()) } == 0 {
            Ok(())
        } else {
            Err(StorageError::Unavailable)
        }
    }

    fn read_at(&mut self, record: Record, offset: u32, out: &mut [u8]) -> Result<(), StorageError> {
        map_read(
            unsafe { record_read(record.id(), offset, out.as_mut_ptr(), out.len()) },
            Some(out.len()),
        )
        .map(|_| ())
    }

    fn replace_at(&mut self, record: Record, offset: u32, bytes: &[u8]) -> Result<(), StorageError> {
        map_read(
            unsafe { record_replace_at(record.id(), offset, bytes.as_ptr(), bytes.len()) },
            Some(bytes.len()),
        )
        .map(|_| ())
    }

    fn usage(&mut self) -> Result<(u32, u32), StorageError> {
        let mut used = 0;
        let mut total = 0;
        if unsafe { record_usage(&mut used, &mut total) } == 0 {
            Ok((used, total))
        } else {
            Err(StorageError::Unavailable)
        }
    }

    fn config_read(&mut self, offset: usize, bytes: &mut [u8]) -> Result<(), StorageError> {
        if unsafe { platform_config_page_read(offset, bytes.as_mut_ptr(), bytes.len()) } == 0 {
            Ok(())
        } else {
            Err(StorageError::Unavailable)
        }
    }

    fn config_write(&mut self, bytes: &[u8; 512]) -> Result<(), StorageError> {
        if unsafe { platform_config_page_write(bytes.as_ptr(), bytes.len()) } == 0 {
            Ok(())
        } else {
            Err(StorageError::Uncertain)
        }
    }

    fn stage_begin(&mut self) -> Result<(), StorageError> {
        if unsafe { record_stage_begin() } == 0 {
            Ok(())
        } else {
            Err(StorageError::Unavailable)
        }
    }

    fn stage_append(&mut self, bytes: &[u8]) -> Result<(), StorageError> {
        if unsafe { record_stage_append(bytes.as_ptr(), bytes.len()) } == 0 {
            Ok(())
        } else {
            Err(StorageError::Unavailable)
        }
    }

    fn stage_commit(&mut self, record: Record) -> Result<(), StorageError> {
        if unsafe { record_stage_commit(record.id()) } == 0 {
            Ok(())
        } else {
            Err(StorageError::Uncertain)
        }
    }

    fn stage_abort(&mut self) {
        unsafe { record_stage_abort() }
    }

    fn remove(&mut self, record: Record) -> Result<(), StorageError> {
        if unsafe { record_remove(record.id()) } == 0 {
            Ok(())
        } else {
            Err(StorageError::Uncertain)
        }
    }

    fn move_record(&mut self, from: Record, to: Record) -> Result<(), StorageError> {
        if unsafe { record_rename(from.id(), to.id()) } == 0 {
            Ok(())
        } else {
            Err(StorageError::Uncertain)
        }
    }
}

impl Device for Clock {
    fn serial(&mut self, output: &mut [u8; 4]) {
        unsafe { board_serial(output.as_mut_ptr()) }
    }

    fn information(&mut self, kind: u8, output: &mut [u8]) -> usize {
        unsafe { board_information(kind, output.as_mut_ptr(), output.len()) }
    }

    fn now(&mut self) -> u32 {
        unsafe { board_now() }
    }

    fn uptime_ms(&mut self) -> u32 {
        unsafe { board_uptime_ms() }
    }

    fn touched(&mut self) -> bool {
        unsafe { board_touched() != 0 }
    }

    fn configuration_changed(&mut self, flags: u32) {
        unsafe { board_configuration_changed(flags) }
    }

    fn wink(&mut self) {
        unsafe {
            (*core::ptr::addr_of_mut!(WINK)).start(board_now());
            board_wink();
        }
    }

    fn progress(&mut self) -> bool {
        true
    }

    fn led(&mut self, on: bool) {
        unsafe { board_led(u8::from(on)) }
    }
}

impl Staging for Scratch {
    fn capacity() -> usize {
        PKE_BYTES
    }

    fn acquire(owner: u8) -> bool {
        unsafe {
            if owner == 0 || PKE_OWNER != 0 {
                return false;
            }
            PKE_OWNER = owner;
            PKE_OPEN = true;
            true
        }
    }

    fn clear() -> bool {
        unsafe {
            if PKE_OWNER == 0 || !PKE_OPEN {
                return false;
            }
            (*core::ptr::addr_of_mut!(PKE)).fill(0);
            PKE_OPEN = false;
            true
        }
    }

    fn release(owner: u8) -> bool {
        unsafe {
            if owner == 0 || PKE_OWNER != owner {
                return false;
            }
            PKE_OWNER = 0;
            PKE_OPEN = false;
            true
        }
    }

    fn read(offset: usize, out: &mut [u8]) -> bool {
        unsafe {
            if PKE_OWNER == 0 || !PKE_OPEN {
                return false;
            }
            let Some(bytes) = offset
                .checked_add(out.len())
                .and_then(|end| (*core::ptr::addr_of!(PKE)).get(offset..end))
            else {
                return false;
            };
            out.copy_from_slice(bytes);
            true
        }
    }

    fn write(offset: usize, input: &[u8]) -> bool {
        unsafe {
            if PKE_OWNER == 0 || !PKE_OPEN {
                return false;
            }
            let Some(bytes) = offset
                .checked_add(input.len())
                .and_then(|end| (*core::ptr::addr_of_mut!(PKE)).get_mut(offset..end))
            else {
                return false;
            };
            bytes.copy_from_slice(input);
            true
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn ck_rp2350_main() -> ! {
    unsafe { canokey_ffi::entry::device::main::<RpProvider>() }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn ck_timer_irq() {
    unsafe { canokey_ffi::entry::timer::irq() }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn ck_timer_set_timeout(callback: Option<unsafe extern "C" fn()>, milliseconds: u16) {
    unsafe { canokey_ffi::entry::timer::set_timeout(callback, milliseconds) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn ck_usb_bus_reset() {
    unsafe { canokey_ffi::entry::usb::bus_reset() }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn ck_usb_suspend() {
    unsafe { canokey_ffi::entry::usb::suspend() }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn ck_usb_resume() {
    unsafe { canokey_ffi::entry::usb::resume() }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn ck_usb_setup(bytes: *const u8, length: u16) {
    unsafe { canokey_ffi::entry::usb::setup(bytes, length) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn ck_usb_in(endpoint: u8) {
    unsafe { canokey_ffi::entry::usb::in_event(endpoint) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn ck_usb_out(endpoint: u8, bytes: *const u8, length: u16) -> u8 {
    unsafe { canokey_ffi::entry::usb::out_event(endpoint, bytes, length) }
}
