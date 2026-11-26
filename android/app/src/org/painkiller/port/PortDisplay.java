package org.painkiller.port;

/** Display mode in the same shape UT3 gives the engine: landscape, width snapped to 8. */
final class PortDisplay {
    private PortDisplay() {}

    static int widthForHeight(int displayW, int displayH, int height) {
        if (displayW <= 0 || displayH <= 0 || displayW < displayH)
            throw new IllegalArgumentException("landscape display required");
        if (height < 8 || height > 8192) throw new IllegalArgumentException("height");
        long width = ((Math.round((double) height * displayW / displayH) + 7) / 8) * 8;
        if (width < 8 || width > 8192) throw new IllegalArgumentException("aspect");
        return (int) width;
    }

    /**
     * Buffer the game lays the interface out in. 100 keeps every device pixel.
     * Above 100 the buffer is smaller, so the same HUD art is larger once it is
     * blitted or run through FSR1 onto the device.
     */
    static int[] logical(int displayW, int displayH, int uiPercent) {
        int percent = Math.max(100, Math.min(150, uiPercent));
        int height = Math.round(displayH * 100f / percent);
        if (height > displayH) height = displayH;
        if (height < 8) height = 8;
        return new int[]{widthForHeight(displayW, displayH, height), height};
    }
}
