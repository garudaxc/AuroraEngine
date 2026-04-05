in vec3 vNormal;
in vec2 vTex;

uniform vec3 DirectionLightDirection0;
uniform vec4 DirectionLightColor0;

layout(location = 0) out vec4 FragColor;

void main()
{
    vec3 n = normalize(vNormal);
    vec3 l = normalize(-DirectionLightDirection0);
    float ndl = max(dot(n, l), 0.0);
    vec3 ambient = vec3(0.12);
    vec3 lit = DirectionLightColor0.rgb * ndl;
    FragColor = vec4(ambient + lit, 1.0);
}
