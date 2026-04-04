
in vec3 vNormal;
in vec2 vTex;

layout(location = 0) out vec4 FragColor;

void main()
{
    vec3 n = normalize(vNormal);
    float shade = 0.35 + 0.65 * abs(n.z);
    FragColor = vec4(vec3(0.15, 0.55, 0.25) * shade + vec3(0.2, 0.15, 0.05) * vTex.x, 1.0);
}
