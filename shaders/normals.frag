uniform mat3 viewRotation;
out vec4 color;

void main() {
    surfaceColor();
    color = vec4(viewRotation * geometricNormal(), 1.0);
}
