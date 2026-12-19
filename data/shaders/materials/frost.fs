#version 330

// frost -- ice and what is made of it (#617 slice 4): the hull material's lighting with the
// two things ice does that rock does not. It is bright, so the albedo is lifted towards a cool
// white before the light is applied and the dark side never goes as dark as rock's; and it
// shines, so its rim is a cool specular edge and a facet that catches the light glints.
//
// Everything is a function of where the fragment is on the object and the light, as in
// hull.fs: no clock but the one the backend wraps, nothing accumulated (#136).

in vec2 fragTexCoord;
in vec4 fragColor;

uniform sampler2D texture0;
uniform vec4 colDiffuse;

uniform vec2  centre;       // item.screenPos -- pixels, origin at the bottom left
uniform float radius;       // item.screenSize -- pixels
uniform vec2  axis;         // item.axis -- which way an elongated part runs; zero if round
uniform vec2  lightDir;     // light.dir -- unit vector toward the light, zero if none
uniform vec4  lightTint;    // light.tint -- the light's own colour, for the rim
uniform vec4  lightSurface; // light.surface -- the same with its hue capped, for the albedo
uniform float lightAmount;  // light.strength, 0..1
uniform float ambient;      // light.ambient -- the floor
uniform float time;         // clock.time

uniform float whiten;       // how far the albedo is lifted towards `frost`
uniform vec3  frost;        // the cool white it is lifted towards
uniform float shine;        // the strength of the glint and of the rim

out vec4 finalColor;

void main()
{
    vec4 texel = texture(texture0, fragTexCoord) * colDiffuse * fragColor;
    if (texel.a <= 0.001)
        discard;

    vec2 local = (radius > 0.5) ? (gl_FragCoord.xy - centre) / radius : vec2(0.0);
    if (dot(axis, axis) > 0.0001)
    {
        vec2 across = vec2(-axis.y, axis.x);
        local = across * dot(local, across);
    }
    float r = min(length(local), 1.0);
    float z = sqrt(max(0.0, 1.0 - r * r));
    vec3 normal = normalize(vec3(local, max(z, 0.001)));
    vec3 toLight = normalize(vec3(lightDir, 0.55));
    float facing = max(0.0, dot(normal, toLight));
    if (dot(lightDir, lightDir) < 0.0001)
        facing = 1.0;

    // Ice is never as dark as rock: light gets in and comes out again, so the night side keeps
    // a good part of its colour.
    float lit = max(ambient + (1.0 - ambient) * facing * lightAmount, 0.35);

    vec3 albedo = mix(texel.rgb, frost, whiten);
    vec3 col = albedo * lit;
    col = mix(col, col * lightSurface.rgb, 0.5 * lightAmount);

    // A cool specular rim, and the glint of a facet turned to the light: a tight highlight
    // that is the reason a block of ice reads as ice and not as pale rock.
    float rim = smoothstep(0.62, 1.0, r) * facing * lightAmount;
    col += mix(lightTint.rgb, frost, 0.5) * rim * 0.7 * shine;
    vec3  half_ = normalize(toLight + vec3(0.0, 0.0, 1.0));
    float glint = pow(max(dot(normal, half_), 0.0), 36.0) * lightAmount;
    col += vec3(1.0) * glint * 0.8 * shine;

    finalColor = vec4(min(col, vec3(1.0)), texel.a);
}
