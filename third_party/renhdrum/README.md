# RenHDrum

[RenHDrum](https://github.com/trzz1214/RenHDrum) by Three-Dola converts HD rumble into DualSense haptics. SuperWonders loads `renhdrum.dll` next to the executable on Windows and supports USB and Bluetooth.

The bundled DLL reports **0.8.0**. Its SHA-256 is `cbacf4eae2527bda6835b155c5d03da519723dfef4aa0b61d61ac796645c7338`.

The runtime requires the 0.x ABI starting at 0.7.0. Bluetooth also requires the Bluetooth report encoder. Check `runtime/src/dualsense_haptics.cpp` when updating the library and refresh the checksum above.

The upstream license files are `LICENSE-MIT`, `LICENSE-APACHE` and `NOTICE`. The library is licensed under MIT OR Apache-2.0.
