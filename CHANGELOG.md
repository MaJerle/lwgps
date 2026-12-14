# Changelog

## Develop

- Statement is processed only once per `$`: repeated line endings (`\r\r\n`) no longer copy the same statement twice, and data before the first `$` is ignored
- Statement end is accepted on `\r` or `\n`, to support `\n`-only line endings
- Checksum must be present with exactly `2` hex characters after `*`, otherwise statement reports `STAT_CHECKSUM_FAIL`
- With `LWGPS_CFG_CRC` disabled, the last term of a statement without `*` is now parsed
- Add `STAT_INVALID_DATA` event, when statement checksum is valid but one of its terms is invalid. Checksum failure has priority
- `GSV`/`GSA` block data (`sats_in_view`, `sats_in_view_desc`, `satellites_ids`) is published only when the complete block is valid, at the end of the next valid statement of another type. Previous epoch data is kept otherwise
- Any invalid statement in a `GSV`/`GSA` block, or any checksum failure while a block is in progress, aborts the whole block. Remaining statements of the block are ignored until a valid statement of another type arrives
- `GSV` series sequence is verified: message numbers must follow `1..num_msgs` without gaps, with the same talker ID, total messages and satellites in view within the series. Block starting in the middle of a series is aborted
- `GSV` with more satellites in view than its series can describe (`4` per message) is invalid
- Fix `lwgps_to_speed` pace units (`LWGPS_SPEED_MPK`, `SPK`, `SP100M`, `MIPM`, `SPM`, `SP100Y`): they multiplied the speed instead of dividing by it. Pace is `0` when speed is `0`

## v2.4.1

- Fix inconsistent satellite data with multi-GNSS receivers (#49): `sats_in_view`, `sats_in_view_desc` and `satellites_ids` are now collected in working buffers and published at once, when the complete `GSV`/`GSA` block of an epoch has been received. They are updated on the first sentence following the block
- `satellites_ids` now packs IDs from all `GSA` statements of the epoch (one per constellation) without empty gaps; its size is set by the new `LWGPS_CFG_SATS_IN_USE_SIZE` option (default `24`)
- `GSV` satellite details are only stored after statement checksum is verified

## v2.4.0

- Fix `LWESP_CFG_DISTANCE_BEARING` misnamed config option, renamed to `LWGPS_CFG_DISTANCE_BEARING`
- Add `GCC-Debug` CMake preset for native builds
- Guard `lwgps_distance_bearing` declaration with `LWGPS_CFG_DISTANCE_BEARING` to match its definition
- Fix GSV cycle boundary detection so a single corrupted non-GSV sentence can no longer leave stale satellite data from the previous epoch mixed into the next one

## v2.3.0

- Add support for differential GPS last time
- Rework library CMake with removed INTERFACE type
- Add `time_valid` and `date_valid` to give information if information from modem is valid
- Fix the platformio library package description
- Improve the satellite management

## v2.2.0

- Split `CMakeLists.txt` files between library and executable
- Change license year to `2023`
- Add `.clang-format` draft
- Deprecate lowercase `lwgps_speed_xxx` enumeration. Temporary implement macro to keep backward compatibility. Will be removed in next major release
- Improve `C++` port

## v2.1.0

- Add configuration settings to be consistend with other LwXX libraries
- Apply code style settings with Artistic style options

## v2.0.0

- Break compatibility with v1.x
- Function prefix set to `lwgps_`
- Macros prefix set to `LWGPS_`
- Added support for PUBX Ublox statement

## v1.1.0

- Use pre-increment instead of post-increment
- Remove buffer library and propose ringbuff instead
- Other code style enhancements

## v1.0.0

- Initial release
