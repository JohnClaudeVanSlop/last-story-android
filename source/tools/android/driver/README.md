# A graphics driver chosen by the player

Adreno chips only. `libdriver.so` opens Android's own Vulkan library once more, in a linker namespace where it takes the driver file the player chose
(Turnip, for instance) in place of the device's. It is loaded only when one is chosen (`WIIKIT_DRIVER`, `vkgl.cpp`); otherwise nothing here runs.

From libadrenotools (github.com/bylaws/libadrenotools, 8fae8ce) and liblinkernsbypass (github.com/bylaws/liblinkernsbypass, aa39758), Copyright Billy Laws,
BSD-2-Clause (`LICENSE`):

- `android_linker_ns.*`, `elf_soname_patcher.*`: unchanged.
- `driver.cpp`, `hook_impl.cpp`, `main_hook.c`: cut down to the loading of a driver. Left out: memory import, file redirection, BCn patch, and forcing the
  chip's clock.

No driver comes with the app.