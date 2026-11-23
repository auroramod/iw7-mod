# RenderDoc capture

IW7-Mod can load RenderDoc before the game creates its D3D11 device. Then the RenderDoc capture keys work in the game.

## Enable

1. Install RenderDoc 1.x (the API 1.6.0 or newer).
2. Start `iw7-mod.exe` with `-renderdoc`.
3. Optional: if RenderDoc is not in the default install folder, add `-renderdoc_path <folder>`. The value is the RenderDoc folder or the full path of `renderdoc.dll`.
4. Do not use `-d3d12`. It creates the device through D3D11On12, and RenderDoc does not capture that path well.

IW7-Mod finds `renderdoc.dll` in this order:

1. A `renderdoc.dll` that is already in the process (the game was started from the RenderDoc UI).
2. `-renderdoc_path`.
3. The RenderDoc install folder from the registry (`HKLM\SOFTWARE\Classes\RenderDoc.RDCCapture.1\DefaultIcon`).
4. `%ProgramFiles%\RenderDoc\renderdoc.dll`.

The game console has `[RenderDoc]` lines after startup. They show the loaded DLL, the API version and the capture path.

## Capture

1. Go to the scene in the game.
2. Push F12 or PrintScreen. RenderDoc captures the next frame.
3. Captures go to `iw7-mod\renderdoc\iw7_*.rdc` in the game folder.
4. Open the `.rdc` file in `qrenderdoc.exe`. You can also use File > Attach to Running Instance in `qrenderdoc.exe` to see the captures of the running game.

## Known problems

- The `directx` component removes `D3D11_CREATE_DEVICE_PREVENT_ALTERING_LAYER_SETTINGS_FROM_REGISTRY` from the device flags when RenderDoc is loaded. Without this change, RenderDoc crashes when the game creates its swap chain.
- Close other overlays (Steam, Discord, MSI Afterburner, ReShade) before a capture. Two D3D11 hooks in one process can crash the game.
