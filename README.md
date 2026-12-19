# gorilla-graphics

C++ Vulkan renderer and native window backends for Gorilla applications. The renderer supports indexed instancing, cubemap sampling, frame capture, and presentation of decoded video frames. Linux uses XCB. The Win32 backend and offscreen backend share the Vulkan renderer.

Run `./build.sh test` or `build.bat test` for the offscreen Vulkan rendering test. The optional HLSL cooker requires DXC and a sibling `gorilla-core` checkout.
