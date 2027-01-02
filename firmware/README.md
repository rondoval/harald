# Controller firmware

Files the controllers need before they are usable. They are not part of Harald and not under its
licence: each is its maker's binary, passed on unchanged under the maker's licence, which is beside
it here and in the release archive (drawer `Firmware/`). The Installer copies the binaries to
`DEVS:Firmware/`, where the stack's setup modules read them when a controller starts.

| File | For | Licence | From |
|---|---|---|---|
| `BCM4345C0.hcd` | CYW43455 on the Raspberry Pi 4, CM4, Pi 5 and CM5 | `LICENCE.cypress` | RPi-Distro `bluez-firmware`, `debian/firmware/broadcom/` |
| `BCM4345C5.hcd` | CYW43456 on some CM4 | `LICENCE.cypress` | the same |
| `BCM43430A1.hcd` | BCM43438 on the Raspberry Pi 3B and Zero W; no transport drives these boards yet | `LICENCE.cypress` | the same |
| `BCM43430B0.hcd` | BCM43436 on the Raspberry Pi Zero 2 W; no transport drives this board yet | `LICENCE.cypress` | the same |
| `rtl8761bu_fw.bin`, `rtl8761bu_config.bin` | Realtek RTL8761BU USB adapters (the one tested) | `LICENCE.rtlwifi_firmware.txt` | linux-firmware, `rtl_bt/` |
| `rtl8761cu_fw.bin`, `rtl8761cu_config.bin` | Realtek RTL8761CU USB adapters | the same | the same |
| `rtl8761a_fw.bin`, `rtl8761a_config.bin` | Realtek RTL8761A USB adapters | the same | the same; the config file is linux-firmware's link to `rtl8761bu_config.bin`, here as a copy |

These are the Realtek chips found in plain USB adapters. The setup module also knows the chips of
WiFi combination adapters; their files are not here.

Fetched on 2026-12-14. `LICENCE.cypress` is linux-firmware's text of the agreement that
`debian/copyright` of the Raspberry Pi repository names for these files.

SHA-256:

```
c096ad4a5c3f06ed7d69eba246bf89ada9acba64a5b6f51b1e9c12f99bb1e1a7  BCM43430A1.hcd
338c2c6631131f516bfc7e64ef0872bd0402e1f98ef9d0c900eef0c814d90a25  BCM43430B0.hcd
51c45e77ddad91a19e96dc8fb75295b2087c279940df2634b23baf71b6dea42c  BCM4345C0.hcd
fb9f4ec2df5301bd35f416384e103c012c5983024c49aa72fbbaf90177512caa  BCM4345C5.hcd
6c28a3f07c6a30ed208c4b64862a23f02b7d93543ea980edd24df16bab45095f  rtl8761a_config.bin
581e5e81f5b51a29f475f8a276be95ad3210b3e3065987541c508e7f7a83a462  rtl8761a_fw.bin
6c28a3f07c6a30ed208c4b64862a23f02b7d93543ea980edd24df16bab45095f  rtl8761bu_config.bin
1d7a9597349ad89344fa16c1913d3e39e9a12e966e417ca16871bc79bbe59edb  rtl8761bu_fw.bin
3142c2732470e4edcdb68edf58cc505b581e38d56b3ec09c64eddcb1d5099507  rtl8761cu_config.bin
525bfa5ab9a3ed74b788f9ac494467c522a436c1bc5290ebcb05c7f920533c09  rtl8761cu_fw.bin
```

To update one, replace the file, the checksum and the date. Never change a binary: both licences
allow passing it on unmodified only.
