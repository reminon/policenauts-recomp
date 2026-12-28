package org.policenauts.pc98;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RuntimeShader;
import android.view.View;

/** CRT scanlines over the whole app. Dark rows are pure black so OLED pixels are off. */
public final class ScanlineView extends View {
    private static final String SHADER =
            "uniform float2 resolution;\n"
            + "uniform float lineSpacing;\n"
            + "uniform float lineWidth;\n"
            + "half4 main(float2 fragCoord) {\n"
            + "    float line = mod(fragCoord.y, lineSpacing);\n"
            + "    if (line < lineWidth) {\n"
            + "        return half4(0.0, 0.0, 0.0, 1.0);\n"
            + "    }\n"
            + "    return half4(0.0, 0.0, 0.0, 0.0);\n"
            + "}\n";

    private final RuntimeShader shader = new RuntimeShader(SHADER);
    private final Paint paint = new Paint();

    public ScanlineView(Context context) {
        super(context);
        shader.setFloatUniform("lineSpacing", 4f);
        shader.setFloatUniform("lineWidth", 1f);
        paint.setShader(shader);
    }

    @Override
    protected void onDraw(Canvas canvas) {
        shader.setFloatUniform("resolution", getWidth(), getHeight());
        canvas.drawRect(0, 0, getWidth(), getHeight(), paint);
    }
}
