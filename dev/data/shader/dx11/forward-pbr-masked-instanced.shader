{
    "id": "forward-pbr-masked-instanced",
    "pass": "ForwardHDR",
    "vertex": {
        "file": "pbr-masked-instanced.vs.hlsl"
    },
    "pixel": {
        "file": "pbr-instanced.ps.hlsl"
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
