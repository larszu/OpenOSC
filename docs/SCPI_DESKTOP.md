# SCPI extensions for desktop clients

These commands work over USBTMC and the virtual COM port. The existing
`WAV:PRE?` and `WAV:DATA?` commands retain their per-channel interface.

## Waveform transfer

| Command | Result |
| --- | --- |
| `WAV:FRAM?` | Fetch the enabled, calibrated channels from one acquisition. Uses the session's `WAV:STAR`, `WAV:STOP`, `WAV:POIN` and `WAV:POIN:MODE` settings. |
| `WAV:VIEW? [buckets]` | Fetch a min/max preview of the window selected by `WAV:STAR` and `WAV:STOP`. The default is 320 buckets. The range is 100 to 1024. |
| `WAV:POIN:MODE STR` | Send every stride-th sample when `WAV:POIN` is nonzero. This is the default. |
| `WAV:POIN:MODE PEAK` | Send the minimum and maximum of each bucket when `WAV:POIN` is nonzero. The bucket size is the stride used by `STR`. A narrow pulse within a bucket contributes to its extrema. |
| `WAV:ENV? [buckets]` | Fetch min/max pairs for the entire acquisition. The default is 1500 buckets. The valid range is 100 to 524288. Leaves the session's waveform settings unchanged. |

`WAV:FRAM?`, `WAV:VIEW?` and `WAV:ENV?` return an IEEE 488.2 definite-length block
with a nine-digit size field. The payload begins with an ASCII line
`sequence,channel_count`. The next line for each included channel is
`CHANn,<preamble>`, where the preamble describes that channel's payload.
All these lines end in LF. The channel data follows in the same order as
the preambles. A final LF terminates the block and is outside its payload.

Preamble type 0 sends one unsigned byte per point. Type 1 sends two bytes
per bucket, minimum followed by maximum. The preamble's point count is
the number of buckets in type 1. The bytes use the same vertical scaling
and offset as the existing `WAV:DATA?` byte format. The last bucket may
contain fewer samples.

In RUN, each frame or envelope query waits for a fresh acquisition.
Set the host read timeout above one second plus the configured record
duration, up to 201 seconds on the slowest acquisition. If no new record
arrives in that time, the reply is `NAN` and the error queue reports `-230`.
In HOLD or after a completed Single, each query returns the held record.

`WAV:VIEW?` prepares the min/max pairs in a small buffer and releases the source record
before the client finishes reading the block. This lets the scope continue acquiring over
a slow connection. The preview has its own bucket count and leaves the session's other
waveform settings in place. The record is released after staging, so use `WAV:FRAM?` to
read measurements or raw samples tied to the frame just received. A preview uses the
workspace shared with `WAV:MEAS?`, and a busy workspace yields `NAN` with `-200`.

`SYST:WIRE:STAT?` reports the GPIO link to the Wireless Module. The comma-separated fields
are baud (0 when the link is off), transactions, accepted replies,
missing replies, interrupted transactions, DMA faults, stream requests, stream output
bytes, legacy exchange output bytes, SCPI input bytes, speed fallbacks, full request
retries, aborted SCPI sessions, requests missing from the module's reply cache,
streams saved for retry after a rate change, and confirmations requested at 500 kbaud before replay.
Counters accumulate since the instrument started.

## Measurements

`WAV:MEAS? SCR` computes measurements for the sample window selected by
`WAV:STAR` and `WAV:STOP`, using the scope's screen-resolution algorithm.
This is also the default for `WAV:MEAS?`. Set both indices to match the
desired view. `WAV:MEAS? REC` computes across the entire record. The
selected channel is `WAV:SOUR`. Both modes use the session's leased frame.
Use `WAV:SNAP` before a standalone measurement query to request a new
acquisition in RUN.

The reply contains these comma-separated fields in order.

```text
frequency_Hz,peak_to_peak_V,rms_V,period_s,mean_V,min_V,max_V,ac_rms_V,duty_pct,
rising_edges,reserved,counter_Hz,amplitude_V,top_V,bottom_V,clipped,frequency_source
```

Unavailable numeric values, including the reserved field, are `NAN`.
`clipped` is 0 or 1. `frequency_source` is `NONE`, `EDGE`, `SPEC`, `CNT` or `CNT?`.
`counter_Hz` is the latest settled hardware counter value.

`CNT` and `CNT?` appear only with **Analyze → Measurements → Short window f/T** set to
**From the counter**. With it, a measurement window that holds fewer than four periods of the
settled count takes `frequency_Hz` and `period_s` from that count, when the record has no
frequency of its own. The count must be of the record's moment: it may end up to 3 s before the
record and must not begin more than 0.5 s after it, so a held record of an earlier moment stays
`NAN`. `CNT?` marks a count that is not Clean (Filtered or Unverified) or that ended more than
0.5 s before the record. `duty_pct` never comes from the count. With the setting Off, the reply
never contains `CNT`.

## Files

`MMEM:CAT? "FOLDER"[,start]` returns `total,count` followed by `count`
pairs of `"filename",size_in_bytes`. Start at offset 0. Add the page's
count to the offset for the next page. If a name is too large for a reply,
the page returns zero entries and queues `-223`. Advance the offset by
one to skip that entry.

`MMEM:DATA? "FOLDER/FILENAME"` returns a definite-length binary block
ending in LF. The block length is the file length in bytes.
`MMEM:DEL "FOLDER/FILENAME"` deletes a file. Read `SYST:ERR?` after a
delete to check whether it succeeded.

Supported folders are `SCREENSHOTS`, `LOGS`, `CAPTURES`, `DECODE` and
`FRA` under `/openosc`. Files still being written are hidden until the
writer commits them. File transfers hold a reader until the transfer ends
or is canceled. Deletion while a file is in use returns `-221`.

Compressed waveform exports use `CAPnnnnn.CSV.GZ` and `CAPnnnnn.RAW.GZ`. Take the filename
from `MMEM:CAT? "CAPTURES"` and download the gzip bytes with `MMEM:DATA?`. Decompress them on
the host to recover the original CSV or RAW file. Save waveforms from the instrument's
**Analyze** menu in either gzip format. Plain `CAPnnnnn.CSV` and `CAPnnnnn.RAW` files from
earlier firmware stay listed and downloadable.

While **Settings → Files & USB → Waveforms** is open on the instrument, including its delete
confirmation and **Clear waveforms**, `MMEM:DEL` of a `CAPTURES` file returns `-221`. While
**Clear waveforms** runs, `MMEM:DATA?` of a waveform file also returns `-221`.

The instrument saves screenshots as PNG. Use the filename from
`MMEM:CAT? "SCREENSHOTS"` to download a stored PNG or an earlier BMP.
`DISP:DATA?` and `HCOP:DATA?` return the live screen as a 320×240 BMP.

`MMEM:UPL:DATA "FILENAME",offset,#<block>` writes a block of up to 512
bytes to `/openosc/UPDATE/FILENAME.TMP`. A longer block returns `-223`, and a
malformed or interrupted one `-161`, as for `SOUR:ARB:DATA` (see
[Limits and errors](AWG.md#limits-and-errors)). Offset 0 starts the upload and
replaces an old `.TMP`. Every other offset must equal the bytes written so
far, or the upload is canceled with `-222`. While another session's upload
is open, offset 0 returns `-221`. A block that finds both file transfer
buffers busy returns `-200`. `MMEM:UPL:END?` closes the file and checks it
as Recovery does before flashing (extension `.OSC` or `.BIN`, header, board,
size, vectors and the CRC of the whole payload; for a format 2 `.OSC` also the
package header, the image CRC and each font pack). A whole image replaces
`FILENAME`, and the reply is `bytes,crc32` for the data received, with the
CRC-32 in decimal. Anything else returns `-230`, removes the `.TMP` and
keeps the old `FILENAME`. If the replacement itself fails (`-200`), the old
`FILENAME` is restored, or at worst kept as `FILENAME.OLD`. While a wireless
download has a file open, `MMEM:UPL:END?` returns `-221` and leaves the upload
open: send it again when the download is done. An upload is canceled when its
session ends or the device shuts down.

`SYST:REC:INST "FILENAME"` restarts into Recovery, which installs
`/openosc/UPDATE/FILENAME` and starts the new firmware without a key press.
A Recovery older than this command stops in its menu instead.

## Serial decoder results

Select **UART (TTL)**, **RS-232**, **RS-485** or **DMX512** on the instrument under
**Analyze → Decoder**. `DEC:PROT?` and `DEC:RES?` report `UART`, `RS232`, `RS485`
or `DMX512`. The CSV returned by `DEC:DATA?` uses the protocol names `uart`, `rs232`,
`rs485` and `dmx512`. The first three use the UART event kinds `uart_data`,
`uart_break` and `uart_fragment`. DMX512 uses `dmx_packet`, `dmx_break` and
`dmx_fragment` in a v3 file with four more columns; see
[DECODER_RS485_DMX512.md](DECODER_RS485_DMX512.md). A `DEC:RES?` status of
`ac_coupled` means an RS-485 or DMX512 source channel was AC coupled and nothing
was decoded.

## Arbitrary waveform

`SOUR:ARB:DATA` loads codes from 0 to 4095 as a binary block of little-endian int16 values: 2 to 1024 on the ZT703S, 20 to 255 on the ZT706S. `SOUR:ARB:DATA?` reads them back as loaded. On the ZT706S, commands that send a frame to the generator module complete when the module confirms it. [Arbitrary waveform generator](AWG.md) lists the commands, limits and errors.

## Idle settings

| Command | Units and choices |
| --- | --- |
| `SYST:POW:TIM[?]` | Minutes, 0 (off), 15, 30 or 60 |
| `SYST:DISP:TIM[?]` | Seconds, 0 (off), 30, 60 or 120 |
| `SYST:DISP:DIM[?]` | Percent of full brightness, 0, 5, 10, 15, 20 or 25 |

These set the same values as the local settings menu. A USB host keeps
idle dimming and automatic power-off suspended.
