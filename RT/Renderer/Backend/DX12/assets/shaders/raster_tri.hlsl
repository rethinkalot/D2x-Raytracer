// ------------------------------------------------------
// Vertex shader

struct VertexInput
{
	float3 Position : POSITION;
	float2 TexCoord : TEXCOORD;
	float4 Color : COLOR;
	uint TextureIndex : TEXTURE_INDEX;
};

struct VertexShaderOutput
{
	float4 Position : SV_POSITION;
	float2 TexCoord : TEXCOORD;
	float4 Color : COLOR;
	uint TextureIndex : TEXTURE_INDEX;
};

VertexShaderOutput VertexShaderEntry(VertexInput IN)
{
	VertexShaderOutput OUT;

	OUT.Position = float4(IN.Position, 1.0f);
	OUT.TexCoord = IN.TexCoord;
	OUT.Color = IN.Color;
	OUT.TextureIndex = IN.TextureIndex;

	return OUT;
}

// ------------------------------------------------------
// Pixel shader

Texture2D g_bindless_srvs[] : register(t0);
SamplerState g_sampler : register(s0);

float3 ConvertToLinear(float3 x)
{
	return select(x < 0.04045f, x / 12.92, pow((x + 0.055) / 1.055, 2.4));
}

float3 ConvertToSRGB(float3 x)
{
	x = saturate(x);
	return select(x < 0.0031308f, x * 12.92, 1.055 * pow(x, 1.0 / 2.4) - 0.055);
}

float4 PixelShaderEntry(VertexShaderOutput IN) : SV_Target
{
	float4 sampled_color = g_bindless_srvs[NonUniformResourceIndex(IN.TextureIndex & 0xFFFF)].SampleLevel(g_sampler, IN.TexCoord, 0);
	// Alpha above 1.5: an sRGB-stored texture (raytracer pack art, e.g. the briefing robot). It is read back
	// as linear, so encode it to sRGB again for this non-sRGB target, then add the optional glow texture
	// (upper 16 bits of TextureIndex = its heap index + 1) unlit, like a glowing face in OpenGL Descent.
	if (IN.Color.a > 1.5)
	{
		// model UVs run outside 0..1 (e.g. the D1 drone's eye faces span v -1.2..0); Descent tiles them, but
		// this sampler clamps, so wrap here (point sampling, no mips: no seam)
		float2 uv = frac(IN.TexCoord);
		sampled_color = g_bindless_srvs[NonUniformResourceIndex(IN.TextureIndex & 0xFFFF)].Sample(g_sampler, uv);
		float3 rgb = IN.Color.rgb * ConvertToSRGB(sampled_color.rgb);
		uint emissive_index = IN.TextureIndex >> 16;
		if (emissive_index != 0) // glow colour where it is brighter than the lit texture (no blow-out)
			rgb = max(rgb, 1.5 * ConvertToSRGB(g_bindless_srvs[NonUniformResourceIndex(emissive_index - 1)].Sample(g_sampler, uv).rgb)); // glow +50 % (as D1)
		return float4(saturate(rgb), sampled_color.a);
	}
	// Negative alpha: a flat colour masked by the texture's alpha, so a glow
	// follows the artwork's shape (dx12_ubitmapm_cs_mask, cockpit gauges).
	if (IN.Color.a < 0.0)
		return float4(IN.Color.rgb, saturate(-IN.Color.a) * sampled_color.a);
	return IN.Color * sampled_color;
}
