layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aTangent;
layout(location = 3) in vec2 aTexCoord;

uniform mat4 mWorldMatrix;
uniform mat4 mViewProjectionMatrix;

out vec3 vNormal;
out vec2 vTex;

void main()
{
    vec4 worldPos = mWorldMatrix * vec4(aPosition, 1.0);
    gl_Position = mViewProjectionMatrix * worldPos;
    vNormal = mat3(mWorldMatrix) * aNormal;
    vTex = aTexCoord;
}
