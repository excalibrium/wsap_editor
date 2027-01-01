# Replay a timing session offline

Open `viewer.html` from the extracted demo in Chromium or Firefox. Drop a JSON file on the page. Select an event, then press `F` to see its frame. Press `0` to return to the full timeline. The arrow keys step through events and `Space` starts or pauses playback.

| Recording | What to inspect |
|---|---|
| `verified-vk180.wui.json` | Filter for `#10` and select **Presented**. The pointer release took 345.11 µs from dispatch to the compositor’s presentation timestamp. Click **Feedback received** to see when the application learned about it. |
| `verified-vk180.wui.json` | Filter for `#19` and select **Redraw wait**. Compare the 10.993 ms wait with the UI thread’s CPU time on the frame. Search for `Waiting for compositor` and `No redraw requested` separately to inspect deferrals and passive input. |
| `injected-lanes.wui.json` | Filter for `Input dispatch` and press `F` after selecting the event. The test deliberately delayed the callback for 53 ms and the I/O poll for 61 ms. The 33 ms overdue timer overlaps the callback. Adding their durations would count some time twice. |

These sessions use synthetic pointer input in an isolated Linux Wayland desktop with two 5120 × 2880 virtual outputs at 200% scale and 180 Hz. Both use Vulkan. The recording includes startup. Its summary covers all retained samples, so its percentiles differ from those of the six-second drag alone.

Timing begins at application input dispatch. Compositor reports on virtual displays cannot establish the time from a physical mouse switch to light reaching the eye. The files contain timing and fixed activity labels. They omit input text, coordinates, filenames, and pixels.

Both files use version 1 of the wui_tk session format. They also open as Chrome Trace Event JSON in Perfetto. The bundled viewer runs offline and requires no application installation.

## Build the portable demo from source

Run `meson setup build` in a fresh wsap_editor checkout to fetch the pinned toolkit. If the subproject is already present, skip this step. From the editor repository root, run the following commands with a new output path.

```sh
python3 demos/timing/build.py wsap-timing-demo.zip
python3 -m zipfile -e wsap-timing-demo.zip .
```

The archive contains the viewer and its license from `subprojects/wui_tk`, this guide, and both recordings. The build script expands the compressed traces without changing their data. You can also decompress a single `.wui.json.gz` file with gzip and open the resulting JSON in an installed viewer.
