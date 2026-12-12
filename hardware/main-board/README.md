# SENTRY main-board PCB

Custom main-board design for the UCF Senior Design SENTRY project, Group 2.
The original supplied file is preserved byte-for-byte. Its embedded EAGLE board
was extracted without modifying nets, placement, routing, footprints or rules.

![Routing overview](images/routing-overview.svg)

This is a routing illustration generated from actual CAD coordinates and
embedded footprints. Copper pours and exact pad stacks are not rendered here;
the native board is the authoritative design. The [original Fusion preview](images/fusion-preview.png)
is included unchanged.

## Included files

| File | Purpose |
|---|---|
| [SD Rev Main Board.fbrd](source/SD%20Rev%20Main%20Board.fbrd) | Original Autodesk Fusion Electronics board archive |
| [Sentry-Main-Board.brd](source/Sentry-Main-Board.brd) | Unchanged EAGLE 9.7 XML board extracted from that archive |
| [Component inventory](exports/component-inventory.csv) | All 97 references, original values, footprints, libraries, manufacturer fields and placement coordinates |
| [Net connections](exports/net-connections.csv) | Signal-to-component/pad references from the board |
| [Board summary](exports/board-summary.json) | Reproducible dimensions, object counts and source hashes |
| [SHA256SUMS](SHA256SUMS) | Hashes of the original archive and extracted board |

The CSV inventory preserves CAD values as designed; it is not a procurement-ready
BOM with normalized part numbers or approved substitutions. Embedded third-party
footprint/library attribution remains in the native files.

## Design snapshot

| Property | Read from the supplied revision |
|---|---|
| Board outline bounds | 160 × 135.56 mm |
| Placed components | 97 |
| Signals / contact references | 98 / 357 |
| Routed segments | 1,012: 777 Top, 235 Bottom |
| Vias / copper-pour objects | 132 / 3 |
| Routing layer identifiers | Top = 1; Bottom = 304 in this Fusion export |

Representative blocks visible in the source:

- **U13:** ESP32-S3-WROOM-1-N16R8 module footprint.
- **U15 / J2:** W5500 and SI-52008-F Ethernet connector footprint.
- **U5 / U6:** TCA9548A I2C mux and MCP23017 GPIO expander.
- **U1:** Silvertel AG97005-FL PoE module footprint.
- **B1:** 18650 holder footprint; power/status, reset and boot interfaces.
- Camera and LCD headers, MQ-2 connector and a sensor header labeled **BME680**.
  The repository's firmware targets a BME688; the CAD label is preserved rather
  than silently relabeled as a different fitted sensor.

## Open the design

Import/upload the `.fbrd` in Autodesk Fusion Electronics, or open/import the
extracted `.brd` as an EAGLE board. Autodesk documents both file types in its
[electronics import API](https://help.autodesk.com/cloudhelp/ENU/Fusion-360-API/files/core_ImportManager_createElectronicsImportOptions.htm)
and [export guidance](https://www.autodesk.com/support/technical/article/caas/sfdcarticles/sfdcarticles/How-to-export-Schematic-and-board-file-from-Fusion-360.html).
The extracted XML retains the original layer names/identifiers and embedded
footprints; this repository does not claim conversion to a different CAD format.

The supplied archive contains the board, not a paired schematic or a complete
manufacturing package. No Gerbers, drill files, new design-rule results or
electrical/production validation are inferred from the upload. Verify the chosen
hardware revision and firmware pin map together when assembling or modifying it.

## Reproduce the exports

From the repository root, using Python's standard library:

```sh
python tools/board_assets.py
python tools/board_assets.py --check
```

The check compares the extracted board against the archive, resolves every
contact reference to an existing footprint pad and verifies the generated
inventory, net list, summary, image and hashes. It is a file-integrity and
documentation check, not an electrical DRC/ERC tool.

SENTRY hardware and PCB work is shared with the Senior Design team. Youssef's
software contributions are described in the repository's main README.
