// The nine procedural surfaces from the Shadertoy palette, evaluated on the native Cat mesh.
// This include is injected into the native fixed-function and combiner pixel shaders.
static const float CITH_MATERIAL_TAU = 6.2831853;

float cith_material_hash3(float3 p) {
    p=frac(p*float3(.1031,.11369,.13787));
    p+=dot(p,p.yxz+19.19);
    return frac((p.x+p.y)*p.z);
}
float cith_material_noise3(float3 p) {
    float3 i=floor(p),f=frac(p);
    f=f*f*(3.-2.*f);
    float2 u=float2(0,1);
    return lerp(lerp(lerp(cith_material_hash3(i),cith_material_hash3(i+u.yxx),f.x),
                   lerp(cith_material_hash3(i+u.xyx),cith_material_hash3(i+u.yyx),f.x),f.y),
               lerp(lerp(cith_material_hash3(i+u.xxy),cith_material_hash3(i+u.yxy),f.x),
                   lerp(cith_material_hash3(i+u.xyy),cith_material_hash3(i+u.yyy),f.x),f.y),f.z);
}

// Elongated object-space noise follows the coat as the camera orbits.
float cith_material_grain(float3 p,float pixel) {
    p.x+=.048*sin(5.*p.y+3.*p.z);
    p.z+=.037*sin(7.*p.y-4.*p.x);
    float3 q=p*float3(39,9,36);
    float coarse=cith_material_noise3(q)-.5, fine=cith_material_noise3(2.24*q+5.)-.5;
    return coarse*(1.-smoothstep(.5,1.6,pixel*39.))+
       .46*fine*(1.-smoothstep(.5,1.6,pixel*88.));
}

float3 cith_material_pigment(float hue, float saturation) {
    float3 wheel = abs(frac(hue+float3(0.0,2.0/3.0,1.0/3.0))*6.0-3.0);
    float3 rgb = lerp((float3)(1.0),clamp(wheel-1.0,0.0,1.0),saturation);
    return pow(rgb,(float3)(2.2));
}
float cith_material_fbm(float3 p) {
    float a = cith_material_noise3(p);
    p = p.yzx*2.03+float3(8.3,2.8,5.1);
    float b = cith_material_noise3(p);
    return (a+0.50*b+0.25*cith_material_noise3(p.zxy*2.01+9.2))/1.75;
}

float cith_material_seaHash2(float2 p) {
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float cith_material_seaNoise2(float2 p) {
    float2 i = floor(p), f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(cith_material_seaHash2(i),
                     cith_material_seaHash2(i + float2(1.0, 0.0)), u.x),
                lerp(cith_material_seaHash2(i + float2(0.0, 1.0)),
                     cith_material_seaHash2(i + float2(1.0, 1.0)), u.x), u.y);
}

float cith_material_seaFbm2(float2 p) {
    float sum = 0.0, amplitude = 0.5;
    [loop] for (int i = 0; i < 3; ++i) {
        sum += amplitude * cith_material_seaNoise2(p);
        p = p * 2.03 + float2(1.7, 9.2);
        amplitude *= 0.5;
    }
    return sum;
}

float3 cith_material_seaPal(float i) {
    if (i < 0.5) return float3(0.680, 0.790, 0.990);
    if (i < 1.5) return float3(0.280, 0.460, 0.940);
    if (i < 2.5) return float3(0.065, 0.195, 0.680);
    if (i < 3.5) return float3(0.012, 0.055, 0.300);
    if (i < 4.5) return float3(0.003, 0.118, 0.234);
    if (i < 5.5) return float3(0.001, 0.008, 0.065);
    return float3(0.0005, 0.003, 0.028);
}

float3 cith_material_paintedSea2D(float2 uv, float t, float pixel) {
    const float3 foamWhite = float3(0.84, 0.89, 1.00);
    const float3 foamBlue = float3(0.32, 0.50, 0.96);
    const float3 abyssNavy = float3(0.0005, 0.003, 0.028);
    const float amp = 1.85;

    float2 wp = uv;
    float2 w1 = float2(
        cith_material_seaFbm2(wp * 0.45 + float2(t * 0.05, 0.0)),
        cith_material_seaFbm2(wp * 0.45 + float2(5.2, -t * 0.04))
    );
    float2 w2 = float2(
        cith_material_seaFbm2(wp * 0.95 + w1 * 1.8 + float2(-t * 0.06, 1.3)),
        cith_material_seaFbm2(wp * 0.95 + w1 * 1.8 + float2(8.3, t * 0.05))
    );
    wp += (w1 - 0.5) * 1.25 + (w2 - 0.5) * 0.35;

    float aa = max(pixel * 1.6, 0.014);
    float baseRow = floor(wp.y);
    float3 col = cith_material_seaPal(5.0);

    // Layer alternating wave rows; frac keeps parity correct for negative rows.
    [loop] for (int i = 2; i >= -2; --i) {
        float fi = baseRow + float(i);
        float seed = cith_material_seaHash2(float2(fi, 3.1));
        float dir = frac(fi * 0.5) < 0.25 ? 1.0 : -1.0;
        float x = wp.x * lerp(0.95, 1.35, seed) + seed * 17.0;
        float ph = t * (0.42 + 0.30 * seed) * dir;

        float wx = x + ph + 0.45 * sin(x + ph) * dir;
        float h = 0.5 + 0.5 * sin(wx);
        h += 0.48 * (cith_material_seaFbm2(float2(x * 0.75 - ph * 0.45, fi * 3.7)) - 0.5);
        h = pow(saturate(h * 0.85 + 0.10), 1.3);

        float crest = fi + amp * h;
        float d = crest - wp.y;
        if (d < -aa * 2.0) continue;

        float cover = smoothstep(-aa, aa, d);
        float v = d / amp;
        float n1 = cith_material_seaFbm2(float2(x * 1.35 - ph * 0.4, v * 5.8 + fi * 7.0));
        float n2 = cith_material_seaNoise2(float2(x * 3.4 + ph * 0.25, v * 16.0 + fi * 2.3));
        float tear = cith_material_seaFbm2(float2(x * 2.6 + n1 * 2.2, v * 11.5 - fi * 3.1));
        float shardPop = smoothstep(0.60, 0.65, tear) * (1.0 - smoothstep(0.78, 0.84, tear));
        float shade = 0.18 + v * 1.12 + (n1 - 0.5) * 0.95 + (n2 - 0.5) * 0.35
                    + (seed - 0.5) * 0.22 + 0.24 * smoothstep(0.0, 0.24, v) - shardPop * 0.24;
        shade = saturate(shade) * 6.0;

        float lvl = floor(shade);
        float k = smoothstep(1.0 - aa * 3.0, 1.0, frac(shade));
        float3 body = lerp(cith_material_seaPal(lvl), cith_material_seaPal(lvl + 1.0), k);
        float glintShard = smoothstep(0.74, 0.77, tear) * smoothstep(0.14, 0.34, v)
                         * (1.0 - smoothstep(0.62, 0.90, v));
        body = lerp(body, cith_material_seaPal(1.0), glintShard * 0.72);

        float rn = cith_material_seaFbm2(float2(x * 2.2 - ph * 0.6, fi * 4.3));
        float cap = smoothstep(0.42, 0.66, rn) * smoothstep(0.24, 0.62, h);
        float jag = 0.55 + 0.50 * cith_material_seaNoise2(float2(x * 5.5 - ph * 0.9, fi * 5.0));
        float rimW = amp * 0.048 * cap * jag;
        float rimM = 1.0 - smoothstep(rimW - aa, rimW + aa, d);
        float fd = cith_material_seaFbm2(float2(x * 2.8 - ph * 0.6, v * 8.5 + fi * 3.0));
        float foam = smoothstep(0.71, 0.74, fd) * (1.0 - smoothstep(0.05, 0.30, v)) * cap;
        body = lerp(body, foamBlue, glintShard * 0.22);
        body = lerp(body, foamWhite, max(rimM, foam) * 0.88);

        float crease = 1.0 - smoothstep(0.0, aa * 1.5, abs(d));
        body = lerp(body, abyssNavy, crease * 0.75);
        col = lerp(col, body, cover);
    }
    return col;
}

// Soft studio light cards evaluated in reflection space.
float3 cith_material_environment(float3 r) {
    float strip = pow(saturate(dot(r,normalize(float3(-0.65,0.68,0.4)))),28.0);
    float softbox = pow(saturate(dot(r,normalize(float3(0.75,0.18,0.6)))),9.0);
    float top = pow(saturate(r.y),5.0);
    return float3(0.035,0.045,0.065)+float3(2.3,2.1,1.8)*strip
         + float3(0.27,0.36,0.54)*softbox+0.14*top;
}

float3 cith_material_coatTangent(float3 n, float3 p) {
    float3 comb = normalize(float3(0.18*sin(4.0*p.y),1.0,0.13));
    float3 t = comb-n*dot(n,comb);
    if (dot(t,t) < 0.002) t = cross(n,float3(1.0,0.0,0.0));
    return normalize(t);
}
float cith_material_fiberLobe(float3 n, float3 t, float3 halfVector, float shift, float power) {
    float3 direction = normalize(t+shift*n);
    float alignment = dot(direction,halfVector);
    float s = sqrt(max(0.0,1.0-alignment*alignment));
    return pow(s,power)*saturate(dot(n,halfVector));
}

// Sparse stars have antialiased cores with resolution-aware intensity.
float cith_material_stars(float2 p, float footprint, float time) {
    float2 cell = floor(p);
    float2 offset = float2(cith_material_hash3(float3(cell,2.7)),cith_material_hash3(float3(cell,8.3)));
    float2 delta = frac(p)-(0.25+0.5*offset);
    float random = cith_material_hash3(float3(cell,5.1));
    float radius = 0.027+0.025*random;
    float aa = max(footprint*0.55,0.012);
    float core = 1.0-smoothstep(radius-aa,radius+aa,length(delta));
    core *= radius*radius/(radius*radius+aa*aa);
    float halo = 0.035*exp(-18.0*length(delta));
    float twinkle = 0.75+0.25*sin(1.4*time+random*36.0);
    return (core+halo)*step(0.955,random)*twinkle;
}

float3 cith_material_nebula(float3 p, float3 n, float3 view, float pixel, float time) {
    float3 cloudColor = (float3)(0.0);
    float transmission = 1.0;
    float3 weights = pow(abs(n),(float3)(5.0));
    weights /= max(weights.x+weights.y+weights.z,0.001);

    [loop] for (int i = 0; i < 5; i++) {
        float depth = 0.045+0.055*float(i);
        float3 q = p-view*depth;
        float3 flow = float3(0.08*time,-0.035*time,0.05*time);
        float warp = cith_material_fbm(q*2.4+flow);
        float cloud = cith_material_fbm(q*7.2+(float3)(warp*2.8)-flow);
        float ribbon = exp(
            -12.0*abs(cloud+0.16*sin(q.y*4.5+warp*5.0)-0.57)
        );
        float islands = smoothstep(0.43,0.64,warp);
        float density = 0.50*ribbon*smoothstep(0.39,0.67,cloud)*islands;
        float3 color = lerp(
            cith_material_pigment(0.765,0.85),
            cith_material_pigment(0.715,0.57),
            smoothstep(0.48,0.62,warp)
        );

        float3 s = q*32.0+(float3)(13.7*float(i));
        float star = cith_material_stars(s.xy,pixel*32.0,time)*weights.z
                   + cith_material_stars(s.zy,pixel*32.0,time)*weights.x
                   + cith_material_stars(s.xz,pixel*32.0,time)*weights.y;

        cloudColor += transmission*
            (color*density*1.75+star*float3(0.87,0.72,1.0)*2.1);
        transmission *= 1.0-density;
    }
    return cloudColor;
}

// Stable three-dimensional cells. Only light inside the cracks moves.
float4 cith_material_fracture(float3 p) {
    float3 base = floor(p);
    float3 local = frac(p);
    float first = 8.0, second = 8.0;
    float3 plate = (float3)(0.5);

    [loop] for (int z = -1; z <= 1; z++) {
        [loop] for (int y = -1; y <= 1; y++) {
            [loop] for (int x = -1; x <= 1; x++) {
                float3 cell = float3(float(x),float(y),float(z));
                float3 seed = base+cell;
                float3 random = float3(
                    cith_material_hash3(seed),cith_material_hash3(seed+17.1),cith_material_hash3(seed+43.7)
                );
                float3 delta = cell+0.15+0.7*random-local;
                float d = dot(delta,delta);
                if (d < first) {
                    second = first;
                    first = d;
                    plate = random;
                } else second = min(second,d);
            }
        }
    }
    return float4(plate,0.5*(sqrt(second)-sqrt(first)));
}

float cith_material_halftone(float2 xy, float darkness, float period) {
    float2 grid = float2(
        0.866*xy.x-0.5*xy.y,
        0.5*xy.x+0.866*xy.y
    )/period;
    float radius = 0.46*sqrt(saturate(darkness));
    float distance = length(frac(grid)-0.5);
    float aa = 0.65/period;
    return (1.0-smoothstep(radius-aa,radius+aa,distance))
         * smoothstep(0.01,0.07,darkness);
}

// A wide leaf shape with curved ribs, evaluated in three planar projections.
float cith_material_fernPattern(float2 uv, float pixel) {
    uv.x += 0.13*sin(uv.y*2.7);
    float across = abs(frac(uv.x)-0.5)*2.0;
    float ribs = abs(sin(CITH_MATERIAL_TAU*(uv.y-0.60*across)));
    float aa = max(pixel*7.0,0.015);
    float branch = 1.0-smoothstep(0.055-aa,0.12+aa,ribs);
    float stem = 1.0-smoothstep(0.04-aa,0.09+aa,across);
    return max(stem,branch*(1.0-smoothstep(0.62,0.98,across)));
}

float3 cith_material_linear(uint mode, uint accent, float3 p, float3 normal,
                           float3 view, float2 screen, float viewportHeight,
                           float time, float pixel) {
    bool coat = accent == 0u;

    float3 light = normalize(float3(-0.60,0.76,0.55));
    float3 back = normalize(float3(0.64,0.45,-0.62));
    float3 halfVector = normalize(light+view);

    // The sample's raymarched self-shadow and AO have no native-mesh equivalent here.
    const float ao = 1.0;
    const float shadow = 1.0;
    float key = saturate((dot(normal,light)+0.20)/1.20)*shadow;
    float nv = saturate(dot(normal,view));
    float rim = 1.0-nv;
    float fresnel = rim*rim*rim;
    float nap = cith_material_grain(p,pixel);
    float specular = pow(saturate(dot(normal,halfVector)),48.0)*shadow;
    float3 reflected = cith_material_environment(reflect(-view,normal));

    // 01 CLASSIC. Neutral black plush, red fabric accessories.
    [branch] if (mode == 1u) {
        if (!coat) {
            float3 red = cith_material_pigment(0.995,0.92);
            return red*(0.12+0.98*key)*ao*(1.0+0.11*nap)
                 + (float3)(0.045)*specular*ao;
        }

        float3 tangent = cith_material_coatTangent(normal,p);
        float velvet = cith_material_fiberLobe(
            normal,tangent,halfVector,-0.32,22.0
        );
        float edge = pow(rim,2.2)*
                     (0.3+0.7*saturate(dot(normal,back)));

        return (float3)(0.009)*(0.24+key)*ao*(1.0+0.32*nap)
             + (float3)(0.031*velvet*key+0.044*edge)*ao;
    }

    // 02 BLUE. Painted deep-sea waves with color glints and foam crests.
    [branch] if (mode == 2u) {
        float3 w = pow(abs(normal), (float3)(8.0));
        w /= max(w.x + w.y + w.z, 0.001);

        const float scale = 4.7;
        float t = time * 0.85;
        float px = pixel * scale;
        float3 cXY = cith_material_paintedSea2D(p.xy * scale, t, px);
        float3 cZY = cith_material_paintedSea2D(p.zy * scale, t, px);
        float3 cXZ = cith_material_paintedSea2D(p.xz * scale, t, px);
        float3 waveCol = cXY * w.z + cZY * w.x + cXZ * w.y;

        float3 litCoat = waveCol * (0.30 + 0.92 * key) * (1.0 + 0.08 * nap);
        float3 deepRim = float3(0.012, 0.095, 0.380) * pow(rim, 2.2) * (0.35 + 0.65 * key);
        return (litCoat + deepRim) * ao + float3(0.10, 0.28, 0.62) * specular * 0.22 * ao;
    }

    // 03 GREEN. Emerald leaf velvet with a slow pulse along luminous ribs.
    [branch] if (mode == 3u) {
        float3 weights = pow(abs(normal),(float3)(6.0));
        weights /= max(weights.x+weights.y+weights.z,0.001);
        float3 q = p*float3(4.0,4.7,4.0);

        float veins = cith_material_fernPattern(q.xy,pixel)*weights.z
                    + cith_material_fernPattern(q.zy,pixel)*weights.x
                    + cith_material_fernPattern(q.xz,pixel)*weights.y;
        float pulse = 0.5+0.5*sin(
            4.5*p.y-1.1*time+2.0*cith_material_fbm(p*3.0)
        );

        float3 emerald = cith_material_pigment(0.377,1.0);
        float3 leaf = cith_material_pigment(0.333,1.0);
        float3 base = lerp(emerald*0.04,emerald*0.07,cith_material_fbm(p*7.0))*
                    (0.07+0.95*pow(key,1.5));
        float3 luminous = leaf*veins*(0.17+0.62*pulse)*
                        (0.55+0.45*key);

        return (base*(1.0+0.22*nap)+luminous+0.16*leaf*fresnel)*ao
             + float3(0.12,0.20,0.12)*specular*ao;
    }

    // 04 ORANGE. Volcanic plates with broad orange shoulders and hot cores.
    [branch] if (mode == 4u) {
        float4 cell = cith_material_fracture(p*5.7+0.19*sin(p.yzx*4.5));
        float aa = pixel*5.7*0.48;
        float width = 0.014+0.015*cith_material_noise3(p*12.0);
        float core = 1.0-smoothstep(width-aa,width+aa,cell.w);
        float shoulder = exp(-20.0*cell.w);
        float3 n = normalize(normal+0.21*(cell.xyz-0.5));
        float3 orange = cith_material_pigment(0.065,0.95);

        float pulse = pow(saturate(
            0.5+0.5*sin(5.0*p.y+3.0*p.x-1.1*time+4.0*cith_material_fbm(p*2.1))
        ),3.0);

        float3 hot = lerp(
            orange,float3(1.0,0.60,0.16),core*(0.35+0.42*pulse)
        );
        float3 emission = (orange*shoulder*0.95+hot*core*2.6)*
                        (0.28+1.3*pulse);
        float3 rock = float3(0.018,0.009,0.005)+orange*0.055;

        return rock*(0.20+0.95*saturate(dot(n,light))*shadow)*ao
             + cith_material_environment(reflect(-view,n))*
               (0.13+0.32*fresnel)*(1.0-core)*ao
             + emission*(0.60+0.40*ao);
    }

    // 05 VIOLET. Moving nebula at several depths beneath purple glass.
    [branch] if (mode == 5u) {
        float3 purple = cith_material_pigment(0.746,0.91);
        float3 clouds = cith_material_nebula(p,normal,view,pixel,time);

        return (purple*(0.028+0.12*key)+clouds*(0.26+0.74*key))*ao
             + reflected*(0.10+0.60*fresnel)*ao
             + cith_material_pigment(0.735,0.66)*fresnel*0.32*ao;
    }

    // 06 CYAN. Sharp cut crystal with per-facet light bands and rainbow dispersion.
    [branch] if (mode == 6u) {
        float3 pRot = float3(
             0.80 * p.x - 0.60 * p.z,
             0.866 * p.y + 0.50 * (0.60 * p.x + 0.80 * p.z),
            -0.50 * p.y + 0.866 * (0.60 * p.x + 0.80 * p.z)
        );
        float4 f1 = cith_material_fracture(p * float3(4.2, 5.2, 4.2));
        float4 f2 = cith_material_fracture(pRot * float3(5.6, 6.8, 5.6) + 2.9);
        float3 cellId = (f1.w < f2.w) ? f1.xyz : f2.xyz;
        float3 facetTilt = normalize((f1.xyz - 0.5) * 0.72 + (f2.xyz - 0.5) * 0.68);
        float3 n = normalize(normal + 0.52 * facetTilt);
        float facetKey = saturate((dot(n, light) + 0.18) / 1.18) * shadow;
        float3 reflDir = reflect(-view, n);

        float3 bandAxis = normalize(cellId - 0.5 + float3(0.01, -0.02, 0.015));
        float proj = dot(p * 11.5, bandAxis) + dot(reflDir, bandAxis) * 3.8 + cellId.x * CITH_MATERIAL_TAU;
        float band1 = 0.5 + 0.5 * sin(proj);
        float band2 = 0.5 + 0.5 * sin(proj * 2.15 + cellId.y * 5.0);
        float crystalBand = saturate(band1 * 0.68 + band2 * 0.32);

        float3 deepSapphire = float3(0.016, 0.095, 0.280);
        float3 glacialBlue = float3(0.045, 0.280, 0.540);
        float3 icyCyan = float3(0.160, 0.600, 0.800);
        float3 crystalWhite = float3(0.660, 0.920, 0.990);
        float tone = saturate(crystalBand * 0.62 + facetKey * 0.48 + (cellId.z - 0.5) * 0.30);
        float3 body = lerp(deepSapphire, glacialBlue, smoothstep(0.08, 0.42, tone));
        body = lerp(body, icyCyan, smoothstep(0.38, 0.74, tone));
        body = lerp(body, crystalWhite, smoothstep(0.72, 0.98, tone) * 0.85);

        float3 envRefl = cith_material_environment(reflDir);
        float specMask = pow(saturate(dot(n, halfVector)), 7.0) * shadow;
        float dispCoord = dot(halfVector - n, bandAxis) * 4.5 + cellId.x;
        float3 spectrum = 0.5 + 0.5 * cos(CITH_MATERIAL_TAU * (dispCoord + float3(0.0, 0.33, 0.67)));
        spectrum = pow(saturate(spectrum), (float3)2.2);
        float hotCore = pow(saturate(dot(n, halfVector)), 120.0) * shadow;

        float3 col = body * (0.34 + 0.82 * facetKey);
        col += envRefl * float3(0.14, 0.50, 0.72) * (0.18 + 0.46 * fresnel);
        col *= 1.0 - specMask * 0.45;
        col += spectrum * specMask * 2.4;
        col += crystalWhite * hotCore * 0.55;
        col += float3(0.08, 0.38, 0.58) * pow(rim, 2.2) * 0.45;
        return col * ao;
    }

    // 07 MAGENTA. Tiled 3D kaleidoscope with high-contrast neon ridges.
    [branch] if (mode == 7u) {
        float t = time * 0.25;
        float3 q = abs(frac(p * 0.7) * 2.0 - 1.0) - 0.5;
        float trap = 1e5;
        float bands = 0.0;
        float phase = 0.0;

        [loop] for (int i = 0; i < 4; ++i) {
            q = abs(q) - float3(0.24, 0.28, 0.24);
            float a = 0.72 + 0.14 * sin(t + float(i) * 1.3);
            float ca = cos(a), sa = sin(a);
            q.xy = float2(ca * q.x + sa * q.y, -sa * q.x + ca * q.y);
            q.xz = float2(ca * q.x - sa * q.z, sa * q.x + ca * q.z);

            float r2 = clamp(dot(q, q), 0.14, 1.0);
            q = q * (0.88 / r2) - float3(0.22, 0.18, 0.22);

            float d = length(q);
            trap = min(trap, d);
            bands += pow(saturate(1.0 - abs(sin(d * 3.8 - t * 2.2))), 6.0)
                  * (0.65 / float(i + 1));
            phase += d * 0.65;
        }

        float cellFill = saturate(1.0 - trap * 0.95);
        float neonLine = saturate(bands * 1.35);
        float3 voidPlum = float3(0.010, 0.0005, 0.018);
        float3 deepMagenta = float3(0.240, 0.0030, 0.140);
        float3 hotMagenta = float3(0.950, 0.0180, 0.440);

        float3 trippy = 0.5 + 0.5 * cos(CITH_MATERIAL_TAU *
            (phase * 0.35 - t * 0.2 + float3(0.92, 0.18, 0.58)));
        float3 lineCol = lerp(hotMagenta, trippy, 0.55);

        float3 base = lerp(voidPlum, deepMagenta, smoothstep(0.15, 0.75, cellFill));
        float3 col = base * (0.25 + 0.95 * key) * (1.0 + 0.15 * nap);
        col += lineCol * neonLine * (0.45 + 0.90 * key);
        col += hotMagenta * pow(rim, 2.2) * (0.40 + 0.55 * key);
        col += reflected * float3(0.35, 0.04, 0.22) * (0.12 + 0.38 * fresnel);
        col += float3(1.0, 0.45, 0.80) * specular * 0.40;

        return col * ao;
    }

    // 08 SILVER-WHITE. Liquid mercury with flowing ripples and studio reflections.
    [branch] if (mode == 8u) {
        float flow = time * 0.22;
        float3 q = p * float3(2.8, 3.2, 2.8);
        float3 warp = float3(
            cith_material_fbm(q + float3(0.0, -flow, flow * 0.4)),
            cith_material_fbm(q + float3(3.7, 1.4, -flow * 0.6)),
            cith_material_fbm(q + float3(1.8, -flow * 0.5, 4.9))
        ) - 0.5;
        float3 wq = q + 1.65 * warp;

        float wave1 = sin(wq.x * 2.4 + wq.y * 2.8 + 1.5 * warp.z);
        float wave2 = cos(wq.y * 3.1 - wq.z * 2.5 + 1.4 * warp.x);
        float wave3 = sin(wq.z * 2.2 - wq.x * 2.6 + 1.6 * warp.y);
        float3 ripple = float3(
            wave1 * 0.6 + wave3 * 0.4,
            wave2 * 0.7 - wave1 * 0.3,
            wave3 * 0.6 + wave2 * 0.4
        );
        float3 liqN = normalize(normal + 0.34 * ripple);
        float3 r = reflect(-view, liqN);

        float band1 = smoothstep(0.15, 0.85, sin(r.y * 5.2 + r.x * 2.4));
        float band2 = smoothstep(0.55, 0.96, sin(r.y * 10.5 - r.z * 4.0 + 1.2));
        float horizon = smoothstep(-0.18, 0.14, r.y);

        float3 darkMercury = float3(0.012, 0.014, 0.018);
        float3 steelMid = float3(0.240, 0.255, 0.285);
        float3 warmSilver = float3(0.780, 0.750, 0.700);
        float3 pureFlash = float3(1.150, 1.150, 1.180);

        float3 chromeEnv = lerp(darkMercury, steelMid, horizon * 0.75 + band1 * 0.25);
        chromeEnv = lerp(chromeEnv, warmSilver, band1 * 0.78);
        chromeEnv += pureFlash * band2 * 0.85;

        float3 studioRefl = cith_material_environment(r);
        chromeEnv += studioRefl * float3(0.85, 0.87, 0.92) * 0.55;

        float liqSpec = pow(saturate(dot(liqN, halfVector)), 96.0) * shadow;
        float liqRim = pow(1.0 - saturate(dot(liqN, view)), 2.8);

        float3 col = chromeEnv * (0.45 + 0.55 * ao);
        col += float3(0.88, 0.90, 0.95) * liqRim * 0.55 * ao;
        col += float3(1.25, 1.22, 1.18) * liqSpec * 0.95 * ao;
        return col;
    }

    // 09 RED. Crimson Damascus with fine layered veins and granular sheen.
    float flow = time * 0.04;
    float3 q = p * float3(2.8, 2.2, 2.8);
    float3 w1 = float3(
        cith_material_fbm(q + float3(0.0, -flow, 0.0)),
        cith_material_fbm(q + float3(4.3, 1.7, 2.9)),
        cith_material_fbm(q + float3(1.9, 6.1, -flow))
    ) - 0.5;
    float3 w2 = float3(
        cith_material_fbm(q * 1.9 + 2.4 * w1 + float3(2.1, -1.3, 3.7)),
        cith_material_fbm(q * 1.9 + 2.4 * w1 + float3(5.8, 3.4, -2.2)),
        0.0
    ) - 0.5;

    float3 wp = q + 1.85 * w1 + 1.15 * w2;
    float baseField = wp.x * 1.35 + wp.y * 0.45 + cith_material_fbm(wp * 1.65) * 3.8;
    float bands = 0.5 + 0.5 * sin(baseField * 5.2 + 2.2 * sin(baseField * 2.1));
    float detail = cith_material_fbm(wp * 4.6);
    float pattern = saturate(bands * 0.68 + detail * 0.42 - 0.12);

    float aa = max(pixel * 12.0, 0.015);
    float veinMask = smoothstep(0.46 - aa, 0.54 + aa, pattern);
    float islandMask = smoothstep(0.64 - aa, 0.74 + aa, pattern);

    float microGrain = cith_material_noise3(p * 54.0) * 0.65 + cith_material_noise3(p * 115.0) * 0.35;
    float visibleGrain = 1.0 - smoothstep(0.5, 1.6, pixel * 65.0);
    float grainTex = lerp(0.88, 0.68 + 0.64 * microGrain, visibleGrain);

    float3 abyssOxblood = float3(0.010, 0.0004, 0.0006);
    float3 darkWine = float3(0.085, 0.0018, 0.0022);
    float3 crimsonVein = float3(0.380, 0.0120, 0.0095);
    float3 brightEdge = float3(0.620, 0.0320, 0.0220);

    float3 albedo = lerp(abyssOxblood, darkWine, smoothstep(0.18, 0.46, pattern));
    albedo = lerp(albedo, crimsonVein * grainTex, veinMask);
    albedo = lerp(albedo, brightEdge * grainTex, islandMask * 0.45);

    float3 n = normalize(normal + 0.09 * (w2 + float3(0.0, 0.0, veinMask - 0.5)));
    float damKey = saturate((dot(n, light) + 0.22) / 1.22) * shadow;
    float damSpec = pow(saturate(dot(n, halfVector)), lerp(48.0, 20.0, veinMask)) * shadow;
    float3 damRefl = cith_material_environment(reflect(-view, n));

    float3 col = albedo * (0.28 + 1.05 * damKey) * (1.0 + 0.14 * nap);
    col += damRefl * lerp(float3(0.16, 0.02, 0.02), float3(0.32, 0.06, 0.05), veinMask) * (0.14 + 0.45 * fresnel);
    col += float3(0.75, 0.12, 0.08) * damSpec * lerp(0.55, 0.28, veinMask);
    col += float3(0.32, 0.015, 0.015) * pow(rim, 2.2) * (0.35 + 0.65 * damKey);

    return col * ao;
}

// p uses stable model coordinates; normal and view are unit vectors in that space.
// The caller retains the original texture for protected surfaces and keeps its alpha.
float3 cith_material_shade(uint material, uint accent, float3 p, float3 normal,
                           float3 view, float2 screen, float viewport_height,
                           float time, float footprint) {
    float3 color = cith_material_linear(material,accent,p,normal,view,screen,
                                       viewport_height,time,max(footprint,0.0001));
    color = 1.0-exp(-max(color,0.0)*1.30);
    return pow(color,1.0/2.2);
}
