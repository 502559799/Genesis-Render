// The Genesis scene is the single source of the camera, lights and root transform.
// Transform matrices are column-major. The glTF's own node transforms stay intact.
const canvas = document.querySelector("canvas");

async function three(spec) {
    const T = await import("three");
    const {GLTFLoader} = await import("./loaders/GLTFLoader.js");
    const {HDRLoader} = await import("./loaders/HDRLoader.js");
    const renderer = new T.WebGLRenderer({canvas, antialias: false});
    const scene = new T.Scene();
    const {fov, near, far, eye} = spec.camera;
    const camera = new T.PerspectiveCamera(fov, canvas.width / canvas.height, near, far);
    camera.position.fromArray(eye);
    camera.lookAt(0, 0, 0);
    const [asset, hdr] = await Promise.all([
        new GLTFLoader().loadAsync("model.glb"), new HDRLoader().loadAsync("light.hdr")
    ]);
    hdr.mapping = T.EquirectangularReflectionMapping;
    scene.environment = hdr;
    scene.environmentIntensity = spec.ibl;
    for (const {direction, color, intensity} of spec.lights) {
        const sun = new T.DirectionalLight(new T.Color(...color), intensity);
        sun.position.fromArray(direction).negate();
        scene.add(sun);
    }
    const root = new T.Group();
    root.matrix.fromArray(spec.matrix);
    root.matrixAutoUpdate = false;
    root.add(asset.scene);
    scene.add(root);
    return () => renderer.render(scene, camera);
}

async function filament(spec) {
    await new Promise(resolve => Filament.init(["model.glb", "light.ktx"], resolve));
    const F = Filament;
    const engine = F.Engine.create(canvas);
    const view = engine.createView();
    const chain = engine.createSwapChain();
    const renderer = engine.createRenderer();
    const scene = engine.createScene();
    const entity = () => F.EntityManager.get().create();
    const camera = engine.createCamera(entity());
    const {fov, near, far, eye} = spec.camera;
    camera.lookAt(eye, [0, 0, 0], [0, 1, 0]);
    camera.setProjectionFov(fov, canvas.width / canvas.height, near, far, F.Camera$Fov.VERTICAL);
    camera.setExposureDirect(1);
    view.setCamera(camera);
    view.setScene(scene);
    view.setViewport([0, 0, canvas.width, canvas.height]);
    view.setAntiAliasing(F.View$AntiAliasing.NONE);
    view.setColorGrading(F.ColorGrading.Builder().toneMapping(F.ColorGrading$ToneMapping.LINEAR).build(engine));
    renderer.setClearOptions({clear: true, clearColor: [0, 0, 0, 1]});
    const ibl = engine.createIblFromKtx1("light.ktx");
    ibl.setIntensity(spec.ibl);
    scene.setIndirectLight(ibl);
    for (const {direction, color, intensity} of spec.lights) {
        const id = entity();
        F.LightManager.Builder(F.LightManager$Type.DIRECTIONAL)
            .color(color).direction(direction).intensity(intensity).castShadows(false).build(engine, id);
        scene.addEntity(id);
    }
    const loader = engine.createAssetLoader();
    const asset = loader.createAsset("model.glb");
    await new Promise(resolve => asset.loadResources(resolve));
    const tm = engine.getTransformManager();
    const root = tm.getInstance(asset.getRoot());
    tm.setTransform(root, spec.matrix);
    root.delete();
    scene.addEntities(asset.getEntities());
    if (!scene.getRenderableCount()) throw new Error("Filament loaded no renderables");
    return () => renderer.render(chain, view);
}

async function run() {
    const spec = await (await fetch("spec.json")).json();
    const draw = await (window.Filament ? filament(spec) : three(spec));
    window.referenceFrames = 0;
    function frame() {
        draw();
        window.referenceFrames++;
        requestAnimationFrame(frame);
    }
    requestAnimationFrame(frame);
}

run().catch(error => { window.referenceError = error.stack || String(error); });
