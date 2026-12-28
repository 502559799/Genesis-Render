// Inverse-projection coefficients account for either NDC depth convention.
// Clear depth stays transparent to the test even for an infinite far plane.
float gsEyeDistance(float z, vec4 coeff)
{
    return -(z * coeff.x + coeff.y) / (z * coeff.z + coeff.w);
}

float gsDepthFade(float scene, float fragment, float distance, vec4 coeff)
{
    if (scene >= 1.0) return 1.0;
    if (distance <= 0.0) return scene >= fragment ? 1.0 : 0.0;
    return clamp((gsEyeDistance(scene, coeff) - gsEyeDistance(fragment, coeff)) / distance, 0.0, 1.0);
}
