// Techniques with annotations between name and brace, duplicate names, mixed
// case keywords, strings containing ; > { and comments. Synthetic only.
// a comment with { ; > and "quotes" must not fool the neutraliser
static const int N = 4;
float4 Bones[8];

texture Tex;
sampler2D S < string UIName = "a; b > c { d"; > = sampler_state {
    Texture = (Tex);
    MinFilter = Point;
    MagFilter = Point;
};

struct VSIn  { float4 pos : POSITION; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };
VSOut VS(VSIn In) {
    VSOut Out; Out.pos = In.pos; Out.uv = In.uv;
    return Out;
}

float4 PS(VSOut In) : COLOR {
    return tex2D(S, In.uv);
}

technique Ambient_Sprites_VS11_PS11
    < string Identifier = "AmbientSprites; > { odd"; int Order = 1; >
{
    pass p0 < string Desc = "pass; > { text"; > {
        VertexShader = compile vs_1_1 VS();
        PixelShader = compile ps_2_0 PS();
        ZEnable = true;
    }
}

// same technique name again, different annotation: a separate effect object;
// GetTechniqueByName returns the first one.
technique Ambient_Sprites_VS11_PS11
    < string Identifier = "AmbientSpritesParticle"; >
{
    pass p1 {
        PixelShader = compile ps_2_0 PS();
    }
}

Technique9 OTHER < string Name = "Mixed; Case"; > {
    pass p2 {
        PixelShader = compile ps_2_0 PS();
    }
}
