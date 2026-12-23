// Measure the interval between distinct, completed app frame callbacks.
// All three players use the same browser clock, including vsync and stalls.
({warmup, samples}) => new Promise((resolve, reject) => {
    let last = null, previousFrame = 0, skipped = 0, count = 0;
    const intervals = [];
    const deadline = performance.now() + 60000;
    function observe(now) {
        const player = window.__genesisPlayer;
        const error = window.referenceError || window.__genesisError || player?.error;
        if (error || player?.scriptErrorCount || player?.alive === false)
            return reject(new Error(error || "Player stopped or reported a script error"));
        if (performance.now() > deadline) return reject(new Error("Timed out waiting for rendered frames"));
        const frame = player ? (player.presented && player.hasPackage ? player.frames : 0) : window.referenceFrames;
        if (frame && frame > previousFrame) {
            if (count >= warmup) {
                if (last !== null) {
                    intervals.push(now - last);
                    skipped += frame - previousFrame - 1;
                }
                last = now;
            }
            previousFrame = frame;
            count++;
        }
        if (intervals.length < samples) return requestAnimationFrame(observe);
        const canvas = document.querySelector("canvas");
        const gl = player ? null : canvas.getContext("webgl2");
        const info = gl?.getExtension("WEBGL_debug_renderer_info");
        resolve({intervals, skipped, size: [canvas.width, canvas.height],
            device: player?.device || (info && gl.getParameter(info.UNMASKED_RENDERER_WEBGL)),
            api: player?.backend || "webgl2"});
    }
    requestAnimationFrame(observe);
})
