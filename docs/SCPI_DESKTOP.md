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
**Analyze → Decoder** or with `DEC:PROT`. [Protocol decoder setup](#protocol-decoder-setup)

`DEC:PROT?` and `DEC:RES?` report `UART`, `RS232`, `RS485` or `DMX512` for these protocols.
The CSV returned by `DEC:DATA?` uses the protocol names `uart`, `rs232`,
`rs485` and `dmx512`. The first three use the UART event kinds `uart_data`,
`uart_break` and `uart_fragment`. DMX512 uses `dmx_packet`, `dmx_break` and
`dmx_fragment` in a v3 file with four more columns; see
[DECODER_RS485_DMX512.md](DECODER_RS485_DMX512.md). A `DEC:RES?` status of
`ac_coupled` means an RS-485 or DMX512 source channel was AC coupled and nothing
was decoded.

## Protocol decoder setup

The `DEC` commands set up the protocol decoder on the ZT703S and ZT706S. They
change the same settings as **Analyze → Decoder**, and the instrument saves them
in the same way. An open decoder menu shows the new values at once. If a value
was being edited on the instrument at that moment, the edit is discarded.

**Switching the decoder on and off**

| Command | Result |
| --- | --- |
| `DEC:PROT <name>` | Select a protocol and switch the decoder on. The names are `UART`, `I2C`, `SPI`, `LIN`, `CAN`, `CANFD`, `RS232`, `RS485` and `DMX512`. |
| `DEC:PROT OFF` | Switch the decoder off. The protocol and all of its settings are kept. |
| `DEC:STAT ON\|OFF` | Switch the decoder on with the protocol it last used, or off. `1` and `0` also work. |
| `DEC:STAT?` | `1` while the decoder is on, `0` while it is off. |
| `DEC:PROT?` | The protocol name while the decoder is on, `OFF` while it is off. |

- `CANFD` selects the CAN decoder, which reads Classical CAN and CAN FD frames.
  `DEC:PROT?` then answers `CAN`.
- When no protocol has ever been selected, `DEC:STAT ON` is refused with error
  -221. Select a protocol with `DEC:PROT` first.
- The decoder starts off, with no protocol selected.

**Decoder settings**

Every setting can be changed at any time, also while the decoder is off. Each
protocol keeps its own settings, and some settings are shared between protocols,
as on the instrument. A query answers with the value in the units shown. Names
and keywords are case-insensitive, in their short or long form.

| Command | Range | Default | Used by |
| --- | --- | --- | --- |
| `DEC:UART:BAUD <n>` | 50 to 20000000 baud | 115200 | UART, RS-232, RS-485 |
| `DEC:UART:BITS <n>` | 5 to 9 data bits | 8 | UART, RS-232, RS-485 |
| `DEC:UART:PAR NONE\|EVEN\|ODD\|MARK\|SPAC` | | `NONE` | UART, RS-232, RS-485 |
| `DEC:UART:STOP 1\|1.5\|2` | stop bits | `1` | UART, RS-232, RS-485 |
| `DEC:UART:BITO LSBF\|MSBF` | bit order | `LSBF` | UART, RS-232, RS-485 |
| `DEC:UART:POL NORM\|INV` | idle high, idle low | `NORM` | UART |
| `DEC:UART:SOUR CHAN1\|CHAN2` | shared single-ended input channel | `CHAN1` | UART, RS-232, LIN, RS-485 and DMX512 receiver mode |
| `DEC:RS232:THR <V>` | −25 to 25 V | 0 V | RS-232 |
| `DEC:RS485:SOUR DIFF\|CHAN1\|CHAN2` | CH1 − CH2, or a receiver's RO output on one channel | `DIFF` | RS-485, DMX512 |
| `DEC:RS485:POL NORM\|INV` | idle high, idle low | `NORM` | RS-485, DMX512 |
| `DEC:RS485:THR <V>` | −400 to 400 V on CH1 − CH2 | 0 V | RS-485, DMX512 |
| `DEC:I2C:SDA CHAN1\|CHAN2` | SDA channel, with SCL on the other channel | `CHAN1` | I2C |
| `DEC:SPI:SCLK CHAN1\|CHAN2` | clock channel, with data on the other channel | `CHAN2` | SPI |
| `DEC:SPI:MODE <n>` | 0 to 3 | 0 | SPI |
| `DEC:SPI:BITS <n>` | 4 to 16 bits a word | 8 | SPI |
| `DEC:SPI:BITO LSBF\|MSBF` | bit order | `MSBF` | SPI |
| `DEC:SPI:WORD PAUS\|MAN` | a word starts after a pause, or at a set point | `PAUS` | SPI |
| `DEC:SPI:PAUS <s>` | 1 ns to 100 ms | 10 µs | SPI, `PAUS` mode |
| `DEC:SPI:POIN <n>` | 0 to 2147483647, the record point of the first word | 0 | SPI, `MAN` mode |
| `DEC:LIN:BAUD <n>` | 50 to 20000000 baud | 19200 | LIN |
| `DEC:LIN:CHEC CLAS\|ENH` | checksum | `ENH` | LIN |
| `DEC:LIN:SOUR CHAN1\|CHAN2` | input channel, the same setting as `DEC:UART:SOUR` | `CHAN1` | LIN |
| `DEC:LIN:LENG <id>,<bytes>` | ID 0 to 63, 0 to 8 data bytes, 0 for unknown | 8 for IDs 60 and 61, else 0 | LIN |
| `DEC:LIN:LENG? <id>` | the data bytes of that ID | | LIN |
| `DEC:CAN:SOUR CHAN1\|CHAN2\|DIFF` | a transceiver's RXD on one channel, or CANH CH1 − CANL CH2 | `CHAN1` | CAN |
| `DEC:CAN:BITR <n>` | 5000 to 1000000 bit/s, nominal rate | 500000 | CAN |
| `DEC:CAN:SAMP <%>` | 10 to 90 % in 0.1 % steps | 75.0 | CAN |
| `DEC:CAN:FD:BITR <n>` | the nominal rate to 10000000 bit/s, CAN FD data phase | 2000000 | CAN |
| `DEC:CAN:FD:SAMP <%>` | 10 to 90 % in 0.1 % steps | 75.0 | CAN |
| `DEC:CAN:THR <V>` | −400 to 400 V on CANH − CANL | 0.7 V | CAN, `DIFF` source |
| `DEC:THR:CHAN1 <V>`, `DEC:THR:CHAN2 <V>` | −400 to 400 V at the probe tip | 1.65 V | Single-ended lines of every protocol except RS-232 |
| `DEC:HYST:MODE AUTO\|MAN` | Auto uses the signal swing in each record | `AUTO` | All protocols |
| `DEC:HYST <V>` | 0 to 100 V, total width of the band around the threshold | 0.2 V | `MAN` mode |

- Whole numbers accept the `K`, `M` and `G` suffixes, for example `DEC:UART:BAUD 38.4K`.
  Voltages accept `V`, `MV` and `UV`, times `S`, `MS`, `US` and `NS`, and
  percentages `%`.
- Voltages are set to 1 mV, times to 1 ns and sample points to 0.1 %. A value
  between two steps is refused.
- Queries answer with keywords in short form, for example `NORM` or `CHAN2`.
  Voltages are in volts with three decimals, times in seconds with nine
  decimals, sample points with one decimal and stop bits as `1`, `1.5` or `2`.
- DMX512 is fixed at 250 kbaud, 8 data bits, no parity and 2 stop bits. Its
  source, polarity and differential threshold use the `DEC:RS485` commands.
- RS-422 is decoded with `RS485`, one direction of the link at a time.
- RS-232 always decodes with inverted polarity, as the standard defines it.
- The menu's view, update mode and minimum pulse are not part of these commands.

**Errors**

A refused command changes nothing, and the error goes to the error queue.

| Error | Cause |
| --- | --- |
| -104 | The number is malformed or has an unsupported unit. |
| -108 | A query was sent with a value. Only `DEC:LIN:LENG?` takes one. |
| -109 | The value is missing. |
| -113 | The command is unknown. |
| -221 | Each value is in range but the combination is not, such as a CAN FD data rate below the nominal rate. Also `DEC:STAT ON` with no protocol selected. |
| -222 | The value is outside its range or between two steps. |
| -224 | The keyword is unknown. |

For CAN, the CAN FD data rate can never be below the nominal rate. To raise both
rates, set `DEC:CAN:FD:BITR` first. To lower both, set `DEC:CAN:BITR` first.

**Results after a change**

A change to the active settings hash drops the previous result. On a held
record, the same record is decoded with the new settings. Until the new result
is ready, `DEC:RES?` and `DEC:DATA?` answer `NAN` with error -230. `DEC:RES?`
reports the hash used to decode the record.

An export already in progress keeps its original result and settings during
framing changes. Turning the decoder off cancels active exports. An in-progress
`DEC:DATA?` completes the announced block length with zero bytes and queues -230.

RS-422 deck control at 38400 baud, 8 data bits, odd parity and 1 stop bit

```text
DEC:PROT RS485
DEC:RS485:SOUR DIFF;POL NORM;THR 0
DEC:UART:BAUD 38400;BITS 8;PAR ODD;STOP 1
DEC:RES?
```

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
