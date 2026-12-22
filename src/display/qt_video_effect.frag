#ifdef GL_ES
precision highp float;
precision mediump int;
#endif

uniform sampler2D source;
uniform lowp float qt_Opacity;
uniform float brightness;
uniform float contrast;
uniform float saturation;
uniform float sharpness;
uniform float effectMode;
uniform float splitPosition;
uniform vec2 texelSize;
varying highp vec2 qt_TexCoord0;

void main()
{
    vec2 uv = qt_TexCoord0;
    vec4 pixel = texture2D(source, uv);
    if (effectMode < 0.5 || (effectMode > 1.5 && uv.x < splitPosition)) {
        gl_FragColor = pixel * qt_Opacity;
        return;
    }

    // Work in straight color, then restore premultiplied alpha for Qt blending.
    vec3 color = pixel.rgb / max(pixel.a, 0.0001);
    if (sharpness > 0.001) {
        vec3 neighbors = texture2D(source, uv + vec2(texelSize.x, 0.0)).rgb
                       + texture2D(source, uv - vec2(texelSize.x, 0.0)).rgb
                       + texture2D(source, uv + vec2(0.0, texelSize.y)).rgb
                       + texture2D(source, uv - vec2(0.0, texelSize.y)).rgb;
        color += sharpness * (4.0 * pixel.rgb - neighbors);
    }
    color = (color - 0.5) * contrast + 0.5 + brightness;
    float luminance = dot(color, vec3(0.2126, 0.7152, 0.0722));
    color = mix(vec3(luminance), color, saturation);
    gl_FragColor = vec4(clamp(color, 0.0, 1.0) * pixel.a, pixel.a) * qt_Opacity;
}
