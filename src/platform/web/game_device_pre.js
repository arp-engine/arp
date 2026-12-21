// Emdawnwebgpu consumes the preinitialized device before entering C++.
// Only the base WebGPU profile is requested. Optional capabilities stay off.
Module.preRun = Module.preRun || [];
Module.preRun.push(function () {
    const dependency = "arp-game-webgpu";
    addRunDependency(dependency);
    async function initialize() {
        if (!navigator.gpu) throw new Error("ARP-WEB-GPU-UNAVAILABLE");
        const adapter = await navigator.gpu.requestAdapter();
        if (!adapter) throw new Error("ARP-WEB-ADAPTER-UNAVAILABLE");
        const device = await adapter.requestDevice();
        device.addEventListener("uncapturederror", event => {
            console.error("ARP-WEB-GPU-ERROR", event.error.message);
        });
        Module.arpWebGpuAdapter = adapter;
        Module.preinitializedWebGPUDevice = device;
    }
    initialize().then(() => removeRunDependency(dependency), error => {
        abort("ARP-WEB-DEVICE: " + error.message);
    });
});
