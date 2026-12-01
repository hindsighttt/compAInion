uniform float blendCutoff;
void main() {
    if (alphaMode == 2 && surfaceColor().a < blendCutoff) discard;
    if (alphaMode == 1) surfaceColor();
}
