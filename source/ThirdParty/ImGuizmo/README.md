# ImGuizmo

FBXViewer uses ImGuizmo 1.83 from upstream commit `664cf2d73864a36b2a8b5091d33fc4578c885eca`. [Upstream source](https://github.com/CedricGuillemet/ImGuizmo/tree/664cf2d73864a36b2a8b5091d33fc4578c885eca)

The `ImGuizmo.cpp` copy uses `fabsf` in place of `ImAbs` for compatibility with the bundled Dear ImGui 1.75. See [MIT license](LICENSE).
