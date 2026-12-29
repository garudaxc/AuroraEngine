{
    "id": "forward-pbr-reflections",
    "pass": "ForwardHDR",
    "vertex": { "file": "pbr.vs.hlsl" },
    "pixel": { "file": "pbr-reflections.ps.hlsl" },
    "defaults": {
        "AlphaCutoff": [0.0],
        "NormalScale": [1.0],
        "OcclusionStrength": [1.0]
    }
}
