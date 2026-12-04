# engine/gateway (layer 4)

Turns protocol messages into typed commands for the subsystems, and their results into messages. The only place that knows both the protocol and the subsystems (ARCHITECTURE.md, section 2).

It will also hold **capture** (writing the received message stream to a file) and **replay** (feeding it back outside the game), the tools that prove parity before each install.

Empty in milestone 0.

## The switch (lot 6, `Render.VulkanBackend`)

`GxSwitchGateway` (protocol messages 27 to 32) renders the GX stream of Wow.exe into the shared images the terminal shows. Its files, by role (card 754):

- `src/GxSwitchGateway.cpp`: the terminal's messages kept as pending requests, the gateway's thread, the answer to `RenderGpuQuery`, the periodic call;
- `src/switch/SwitchSession.cpp`: one session: opening it (stream section, events, Vulkan, shared images), the stream loop frame by frame, the frame's end and `-done`;
- `src/switch/SwitchRing.*`: the chunks read out of the GXST ring, in place or copied when they wrap;
- `src/switch/SwitchStats.*`: the statistics, the frame lines and the `gx switch (periodic, 10 s)` lines;
- `src/switch/SwitchStatus.*`: `GxSwitchStatus` (1 running, 2 refused or failed, 3 stopped) and the lines of a refusal or a failure (card 741).

The log lines of each file are listed at its top.
