# Vendored VISE public header

This directory contains the minimal VISE public C ABI header needed to build the
PhoneKit native plugin (`native/phonekit/phonekit.asi`).

| File | Provenance |
|---|---|
| `include/vise.h` | Copied from the VISE repository (`sdk/include/vise.h`), VISE 0.8.0 / ABI 1.8 |
| `LICENSE` | VISE MIT License (Copyright (c) 2026 letilav0) |

Upstream project: <https://github.com/letilav0/VISE>

VISE is licensed under the MIT License. The header is vendored unmodified so the
public repository can build PhoneKit without requiring a local VISE source
checkout. Override `VISE_SDK_INCLUDE` when invoking `native/phonekit/build.cmd` to
build against a different VISE SDK include directory.
