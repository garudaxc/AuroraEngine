{
    "id": "forward-pbr-masked",
    "pass": "ForwardHDR",
    "vertex": {
        "file": "pbr-masked.vs.hlsl"
    },
    "pixel": {
        "file": "pbr.ps.hlsl"
    },
    "defaults": {
        "AlphaCutoff": [
            0.0
        ],
        "NormalScale": [
            1.0
        ],
        "OcclusionStrength": [
            1.0
        ]
    }
}
