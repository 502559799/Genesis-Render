# Vision models (MediaPipe)

These model files are the pretrained models shipped with the MediaPipe Tasks
model bundles referenced by the engine's vision module.  They are unmodified;
the engine's own TFLite interpreter (see `src/genesis/vision/ml`) executes
them on the CPU.

| File | Source bundle | SHA-256 |
|---|---|---|
| `face_detector.tflite` | `face_landmarker.task` | `b4578f35940bf5a1a655214a1cce5cab13eba73c1297cd78e1a04c2380b0152f` |
| `face_landmarks_detector.tflite` | `face_landmarker.task` | `c7d54204ce0448474c7f3fa9af494787c0965cbdd6f20fc72867e43046bd43d5` |
| `face_blendshapes.tflite` | `face_landmarker.task` | `4f36dded049db18d76048567439b2a7f58f1daabc00d78bfe8f3ad396a2d2082` |
| `hand_detector.tflite` | `hand_landmarker.task` | `945f713bc23570bd4ed60f848c401dc8eaf95713183d43ba14cf12e467d27a7d` |
| `hand_landmarks_detector.tflite` | `hand_landmarker.task` | `6acda74af3fbf40e68265c20c7394b2bad81a16a481dcd79ad7a081887c3d6b9` |
| `gesture_embedder.tflite` | nested `hand_gesture_recognizer.task` | `54abe78de1d1cd5e3cdaa0dab01db18e3ec7e09a76e7c3b5fa278572f7a60977` |
| `canned_gesture_classifier.tflite` | nested `hand_gesture_recognizer.task` | `62a87ded76da05155f6a59c8babb4c537c138c25138b29450fb030e207a5c0e9` |

Official download locations (MediaPipe Tasks, float16, version 1):

```
https://storage.googleapis.com/mediapipe-models/face_landmarker/face_landmarker/float16/1/face_landmarker.task
https://storage.googleapis.com/mediapipe-models/hand_landmarker/hand_landmarker/float16/1/hand_landmarker.task
https://storage.googleapis.com/mediapipe-models/gesture_recognizer/gesture_recognizer/float16/1/gesture_recognizer.task
```

`gesture_recognizer.task` contains a nested `hand_gesture_recognizer.task` zip
with `gesture_embedder.tflite` and `canned_gesture_classifier.tflite`.

The models are distributed by Google under the Apache License 2.0; see
`LICENSE-APACHE-2.0.txt`.  `testdata/` contains test images from the
MediaPipe repository (Apache-2.0 as well) used by the unit tests.

`golden/` contains float32 reference outputs produced by the official
`tflite-runtime` 2.14.0 on the deterministic input pattern used in
`tests/test_vision.cpp`; they are used to verify the engine's interpreter
operator by operator.
