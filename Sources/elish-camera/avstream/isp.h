#pragma once

// Elish CPU ISP. Included after AV_DEVICE_CONTEXT in avstream.c.
static USHORT
AvAverage2(_In_ USHORT A, _In_ USHORT B)
{
    return (USHORT)(((ULONG)A + (ULONG)B + 1UL) / 2UL);
}

static ULONG
AvFrontAveragePixel2(_In_ ULONG A, _In_ ULONG B)
{
    return 0xFF000000UL |
        (((((A >> 16) & 0xFFUL) + ((B >> 16) & 0xFFUL) + 1UL) >> 1) << 16) |
        (((((A >> 8) & 0xFFUL) + ((B >> 8) & 0xFFUL) + 1UL) >> 1) << 8) |
        ((((A & 0xFFUL) + (B & 0xFFUL) + 1UL) >> 1));
}

static ULONG
AvFrontAveragePixel4(_In_ ULONG A, _In_ ULONG B,
                     _In_ ULONG C, _In_ ULONG D)
{
    return 0xFF000000UL |
        (((((A >> 16) & 0xFFUL) + ((B >> 16) & 0xFFUL) +
           ((C >> 16) & 0xFFUL) + ((D >> 16) & 0xFFUL) + 2UL) >> 2) << 16) |
        (((((A >> 8) & 0xFFUL) + ((B >> 8) & 0xFFUL) +
           ((C >> 8) & 0xFFUL) + ((D >> 8) & 0xFFUL) + 2UL) >> 2) << 8) |
        (((A & 0xFFUL) + (B & 0xFFUL) +
          (C & 0xFFUL) + (D & 0xFFUL) + 2UL) >> 2);
}

static ULONG
AvFrontAddLumaDetail(_In_ ULONG Pixel, _In_ LONG Delta)
{
    LONG r = (LONG)((Pixel >> 16) & 0xFFUL) + Delta;
    LONG g = (LONG)((Pixel >> 8) & 0xFFUL) + Delta;
    LONG b = (LONG)(Pixel & 0xFFUL) + Delta;

    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return 0xFF000000UL | ((ULONG)r << 16) |
        ((ULONG)g << 8) | (ULONG)b;
}

static ULONG
AvFrontApplyAndroidCac(_In_ ULONG Pixel, _In_ ULONG Reference)
{
    LONG r = (LONG)((Pixel >> 16) & 0xFFUL);
    LONG g = (LONG)((Pixel >> 8) & 0xFFUL);
    LONG b = (LONG)(Pixel & 0xFFUL);
    LONG rr = (LONG)((Reference >> 16) & 0xFFUL);
    LONG rg = (LONG)((Reference >> 8) & 0xFFUL);
    LONG rb = (LONG)(Reference & 0xFFUL);
    LONG y = (r + 2 * g + b) >> 2;
    LONG ry = (rr + 2 * rg + rb) >> 2;
    LONG cr = r - y;
    LONG cb = b - y;
    LONG refCr = rr - ry;
    LONG refCb = rb - ry;
    LONG dy = y - ry;
    LONG dcr = cr - refCr;
    LONG dcb = cb - refCb;

    if (dy < 0) dy = -dy;
    if (dcr < 0) dcr = -dcr;
    if (dcb < 0) dcb = -dcb;
    /* Exact front CAC22 spot thresholds from the OV8856 factory profile. */
    if (dy < 10 || (dcr <= 40 && dcb <= 40)) {
        return Pixel;
    }
    if (cr > refCr + 40) cr = refCr + 40;
    if (cr < refCr - 40) cr = refCr - 40;
    if (cb > refCb + 40) cb = refCb + 40;
    if (cb < refCb - 40) cb = refCb - 40;
    r = y + cr;
    b = y + cb;
    g = y - (54 * cr + 19 * cb) / 183;
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return 0xFF000000UL | ((ULONG)r << 16) |
        ((ULONG)g << 8) | (ULONG)b;
}

static VOID
AvFrontUpscaleWithBayerDetail(
    _Inout_ PAV_DEVICE_CONTEXT Device,
    _In_reads_(RawWidth * RawHeight) const USHORT *Raw,
    _In_ ULONG RawWidth,
    _In_ ULONG RawHeight,
    _In_reads_(AV_COLOR_WIDTH * AV_COLOR_HEIGHT) const ULONG *Base,
    _Out_writes_(AV_OUTPUT_WIDTH * AV_OUTPUT_HEIGHT) PULONG Output,
    _In_ BOOLEAN EnableRawDetail)
{
    ULONG detailStrengthQ8 = 0;
    ULONG detailThresholdRaw = 64UL;
    ULONG baseX;
    ULONG baseY;

    /* Recover promptly after a scheduler/conversion spike.  Normal frames
     * retain AV136 detail; only the frame following a >90 ms conversion
     * omits the optional native-detail reconstruction. */
    if (EnableRawDetail &&
        InterlockedCompareExchange(
            &Device->LastConversionDurationUs, 0, 0) <=
            AV_CONVERSION_OVERLOAD_US &&
        RawWidth == AV_OUTPUT_WIDTH &&
        RawHeight == AV_OUTPUT_HEIGHT) {
        ULONG p95 = (ULONG)InterlockedCompareExchange(
            &Device->AndroidLtmP95, 0, 0);

        /*
         * Reconstruct native 1280x960 green/luma detail after NR.  The old
         * fixed 64/1023 gate discarded skin, cloth and fan detail even in a
         * well-lit scene.  Keep a conservative gate in low light but never
         * switch the path off: a dim frame that loses all of its native detail
         * reads as painted, which is what the denoiser below then has to undo.
         */
        if (p95 >= AV_FRONT_DENOISE_OFF_P95) {
            detailStrengthQ8 = 320UL;
            detailThresholdRaw = 12UL;
        } else if (p95 > AV_FRONT_DENOISE_FULL_P95) {
            ULONG sceneQ10 =
                ((p95 - AV_FRONT_DENOISE_FULL_P95) * 1024UL + 48UL) /
                (AV_FRONT_DENOISE_OFF_P95 -
                 AV_FRONT_DENOISE_FULL_P95);

            detailStrengthQ8 =
                192UL + ((sceneQ10 * 128UL + 512UL) >> 10);
            detailThresholdRaw = 24UL -
                ((sceneQ10 * 12UL + 512UL) >> 10);
        } else {
            detailStrengthQ8 = 192UL;
            detailThresholdRaw = 24UL;
        }
    }
    for (baseY = 0; baseY < AV_COLOR_HEIGHT; ++baseY) {
        ULONG previousY = baseY != 0UL ? baseY - 1UL : baseY;
        ULONG outputY = baseY * 2UL;

        for (baseX = 0; baseX < AV_COLOR_WIDTH; ++baseX) {
            ULONG previousX = baseX != 0UL ? baseX - 1UL : baseX;
            ULONG p00 = Base[baseY * AV_COLOR_WIDTH + baseX];
            ULONG pLeft = Base[baseY * AV_COLOR_WIDTH + previousX];
            ULONG pUp = Base[previousY * AV_COLOR_WIDTH + baseX];
            ULONG pUpLeft =
                Base[previousY * AV_COLOR_WIDTH + previousX];
            ULONG outputX = baseX * 2UL;

            if (!Device->Rear) p00 = AvFrontApplyAndroidCac(
                p00, AvFrontAveragePixel4(p00, pLeft, pUp, pUpLeft));
            /*
             * A decoded RGB sample is located at the centre of its 2x2 Bayer
             * cell. Centre the half-pixel chroma grid on the native luma grid.
             */
            ULONG topLeft = AvFrontAveragePixel4(
                p00, pLeft, pUp, pUpLeft);
            ULONG topRight = AvFrontAveragePixel2(p00, pUp);
            ULONG bottomLeft = AvFrontAveragePixel2(p00, pLeft);
            ULONG bottomRight = p00;

            if (detailStrengthQ8 != 0UL) {
                ULONG evenX = (AV_COLOR_WIDTH - 1UL - baseX) * 2UL;
                ULONG evenY = baseY * 2UL;
                ULONG green0 = Raw[evenY * RawWidth + evenX + 1UL];
                ULONG green1 = Raw[(evenY + 1UL) * RawWidth + evenX];
                ULONG greenAverage = (green0 + green1 + 1UL) >> 1;
                ULONG greenIndex;
                ULONG greenBLeft;
                ULONG greenBUp;
                ULONG greenRRight;
                ULONG greenRDown;
                ULONG greenB;
                ULONG greenR;
                LONG deltaTopLeft;
                LONG deltaTopRight;
                LONG deltaBottomLeft;
                LONG deltaBottomRight;

                /* Reconstruct the two missing native-resolution green sites. */
                greenBLeft = evenX >= 2UL ?
                    Raw[evenY * RawWidth + evenX - 1UL] : green0;
                greenBUp = evenY >= 2UL ?
                    Raw[(evenY - 1UL) * RawWidth + evenX] : green1;
                greenRRight = evenX + 2UL < RawWidth ?
                    Raw[(evenY + 1UL) * RawWidth + evenX + 2UL] : green1;
                greenRDown = evenY + 2UL < RawHeight ?
                    Raw[(evenY + 2UL) * RawWidth + evenX + 1UL] : green0;
                greenB = (green0 + green1 + greenBLeft + greenBUp + 2UL) >> 2;
                greenR = (green0 + green1 + greenRRight + greenRDown + 2UL) >> 2;

                /*
                 * The chroma base is 640x480, but the sensor luma is really
                 * 1280x960.  Restore that native green/luma plane at all four
                 * Bayer sites.  Horizontal mirror changes BGGR to GBRG in the
                 * delivered image: G0, B, R, G1.
                 */
                {
                    LONG outputLuma = (LONG)(
                        (((p00 >> 16) & 0xFFUL) +
                         2UL * ((p00 >> 8) & 0xFFUL) +
                         (p00 & 0xFFUL)) >> 2);
                    LONG scaleQ8;
                    LONG rawDelta;
                    LONG magnitude;
                    greenIndex = greenAverage < AV_RAW_LUT_SIZE ?
                        greenAverage : AV_RAW_LUT_SIZE - 1UL;
                    scaleQ8 = (LONG)(((ULONG)outputLuma *
                        Device->DetailReciprocalQ16[greenIndex] + 128UL) >> 8);
                    if (scaleQ8 > 768) scaleQ8 = 768;
                    rawDelta = (LONG)green0 - (LONG)greenAverage;
                    magnitude = rawDelta < 0 ? -rawDelta : rawDelta;
                    deltaTopLeft = magnitude > (LONG)detailThresholdRaw ?
                        ((rawDelta < 0 ? -(magnitude - (LONG)detailThresholdRaw) : magnitude - (LONG)detailThresholdRaw) * scaleQ8 * (LONG)detailStrengthQ8) >> 16 : 0;
                    rawDelta = (LONG)greenB - (LONG)greenAverage;
                    magnitude = rawDelta < 0 ? -rawDelta : rawDelta;
                    deltaTopRight = magnitude > (LONG)detailThresholdRaw ?
                        ((rawDelta < 0 ? -(magnitude - (LONG)detailThresholdRaw) : magnitude - (LONG)detailThresholdRaw) * scaleQ8 * (LONG)detailStrengthQ8) >> 16 : 0;
                    rawDelta = (LONG)greenR - (LONG)greenAverage;
                    magnitude = rawDelta < 0 ? -rawDelta : rawDelta;
                    deltaBottomLeft = magnitude > (LONG)detailThresholdRaw ?
                        ((rawDelta < 0 ? -(magnitude - (LONG)detailThresholdRaw) : magnitude - (LONG)detailThresholdRaw) * scaleQ8 * (LONG)detailStrengthQ8) >> 16 : 0;
                    rawDelta = (LONG)green1 - (LONG)greenAverage;
                    magnitude = rawDelta < 0 ? -rawDelta : rawDelta;
                    deltaBottomRight = magnitude > (LONG)detailThresholdRaw ?
                        ((rawDelta < 0 ? -(magnitude - (LONG)detailThresholdRaw) : magnitude - (LONG)detailThresholdRaw) * scaleQ8 * (LONG)detailStrengthQ8) >> 16 : 0;
                }
                /* Android preview ASF30 layer-1 clamp is exactly +/-32. */
                if (deltaTopLeft < -32) deltaTopLeft = -32;
                if (deltaTopLeft > 32) deltaTopLeft = 32;
                if (deltaTopRight < -32) deltaTopRight = -32;
                if (deltaTopRight > 32) deltaTopRight = 32;
                if (deltaBottomLeft < -32) deltaBottomLeft = -32;
                if (deltaBottomLeft > 32) deltaBottomLeft = 32;
                if (deltaBottomRight < -32) deltaBottomRight = -32;
                if (deltaBottomRight > 32) deltaBottomRight = 32;
                if (deltaTopLeft != 0) {
                    topLeft = AvFrontAddLumaDetail(topLeft, deltaTopLeft);
                }
                if (deltaTopRight != 0) {
                    topRight = AvFrontAddLumaDetail(topRight, deltaTopRight);
                }
                if (deltaBottomLeft != 0) {
                    bottomLeft = AvFrontAddLumaDetail(bottomLeft, deltaBottomLeft);
                }
                if (deltaBottomRight != 0) {
                    bottomRight = AvFrontAddLumaDetail(bottomRight, deltaBottomRight);
                }
            }
            Output[outputY * AV_OUTPUT_WIDTH + outputX] = topLeft;
            Output[outputY * AV_OUTPUT_WIDTH + outputX + 1UL] = topRight;
            Output[(outputY + 1UL) * AV_OUTPUT_WIDTH + outputX] = bottomLeft;
            Output[(outputY + 1UL) * AV_OUTPUT_WIDTH + outputX + 1UL] =
                bottomRight;
        }
    }
}

static VOID
AvInitializeFactoryLsc(_Inout_ PAV_DEVICE_CONTEXT Device)
{
    ULONG row;
    ULONG x;
    ULONG y;

    if (InterlockedCompareExchange(
            &Device->FactoryTuningInitialized, 0, 0) != 0) {
        return;
    }
    for (row = 0; row < AV_FACTORY_LSC_ROWS; ++row) {
        for (x = 0; x < AV_OUTPUT_WIDTH; ++x) {
            ULONG positionQ10 =
                (x * ((AV_FACTORY_LSC_COLS - 1UL) << 10)) /
                (AV_OUTPUT_WIDTH - 1UL);
            ULONG column = positionQ10 >> 10;
            ULONG weightQ10 = positionQ10 & 1023UL;
            ULONG base;

            if (column >= AV_FACTORY_LSC_COLS - 1UL) {
                column = AV_FACTORY_LSC_COLS - 2UL;
                weightQ10 = 1024UL;
            }
            base = row * AV_FACTORY_LSC_COLS + column;
            Device->FactoryLscR[row][x] = (USHORT)(
                ((ULONG)MESH(R)[base] *
                     (1024UL - weightQ10) +
                 (ULONG)MESH(R)[base + 1UL] *
                     weightQ10 + 512UL) >> 10);
            Device->FactoryLscG[row][x] = (USHORT)(
                ((ULONG)MESH(G)[base] *
                     (1024UL - weightQ10) +
                 (ULONG)MESH(G)[base + 1UL] *
                     weightQ10 + 512UL) >> 10);
            Device->FactoryLscB[row][x] = (USHORT)(
                ((ULONG)MESH(B)[base] *
                     (1024UL - weightQ10) +
                 (ULONG)MESH(B)[base + 1UL] *
                     weightQ10 + 512UL) >> 10);
        }
    }
    for (y = 0; y < AV_OUTPUT_HEIGHT; ++y) {
        ULONG positionQ10 =
            (y * ((AV_FACTORY_LSC_ROWS - 1UL) << 10)) /
            (AV_OUTPUT_HEIGHT - 1UL);
        ULONG yRow = positionQ10 >> 10;
        ULONG yWeightQ10 = positionQ10 & 1023UL;

        if (yRow >= AV_FACTORY_LSC_ROWS - 1UL) {
            yRow = AV_FACTORY_LSC_ROWS - 2UL;
            yWeightQ10 = 1024UL;
        }
        Device->FactoryLscYRow[y] = (USHORT)yRow;
        Device->FactoryLscYWeightQ10[y] = (USHORT)yWeightQ10;
    }
    /*
     * AV119: The colour conversion works on one sample per 2x2 Bayer cell.
     * Resolve the 17x13 factory mesh to that exact grid once, instead of
     * doing six interpolating multiplies for every pixel of every frame.
     */
    for (y = 0; y < AV_COLOR_HEIGHT; ++y) {
        ULONG outputY = y * 2UL;
        ULONG yRow = Device->FactoryLscYRow[outputY];
        ULONG yWeightQ10 = Device->FactoryLscYWeightQ10[outputY];

        for (x = 0; x < AV_COLOR_WIDTH; ++x) {
            ULONG outputX = x * 2UL;
            ULONG index = y * AV_COLOR_WIDTH + x;
            ULONG topIndex = yRow * AV_OUTPUT_WIDTH + outputX;
            ULONG bottomIndex = topIndex + AV_OUTPUT_WIDTH;

            Device->FactoryBaseLscR[index] = (USHORT)(
                ((ULONG)(&Device->FactoryLscR[0][0])[topIndex] *
                     (1024UL - yWeightQ10) +
                 (ULONG)(&Device->FactoryLscR[0][0])[bottomIndex] *
                     yWeightQ10 + 512UL) >> 10);
            Device->FactoryBaseLscG[index] = (USHORT)(
                ((ULONG)(&Device->FactoryLscG[0][0])[topIndex] *
                     (1024UL - yWeightQ10) +
                 (ULONG)(&Device->FactoryLscG[0][0])[bottomIndex] *
                     yWeightQ10 + 512UL) >> 10);
            Device->FactoryBaseLscB[index] = (USHORT)(
                ((ULONG)(&Device->FactoryLscB[0][0])[topIndex] *
                     (1024UL - yWeightQ10) +
                 (ULONG)(&Device->FactoryLscB[0][0])[bottomIndex] *
                     yWeightQ10 + 512UL) >> 10);
        }
    }
    for (x = 0; x < AV_RAW_LUT_SIZE; ++x) {
        ULONG linear;
        ULONG gammaIndex;
        ULONG fractionQ10;
        ULONG output10;
        ULONG detailDenominator = x > 64UL ? x - 64UL : 1UL;

        Device->DetailReciprocalQ16[x] =
            (65536UL + detailDenominator / 2UL) / detailDenominator;

        if (x <= AV_FACTORY_BLACK_LEVEL) {
            linear = 0;
        } else {
            linear = ((x - AV_FACTORY_BLACK_LEVEL) * 1023UL +
                (1023UL - AV_FACTORY_BLACK_LEVEL) / 2UL) /
                (1023UL - AV_FACTORY_BLACK_LEVEL);
        }
        Device->LinearLut[x] = (USHORT)linear;
        if (x >= 1023UL) {
            Device->ToneLutR[x] = 255U;
            continue;
        }
        gammaIndex = x >> 2;
        fractionQ10 = (x & 3UL) << 8;
        output10 =
            ((ULONG)FACTORY(Gamma)[gammaIndex] *
                 (1024UL - fractionQ10) +
             (ULONG)FACTORY(Gamma)[gammaIndex + 1UL] *
                 fractionQ10 + 512UL) >> 10;
        output10 = (output10 + 2UL) >> 2;
        Device->ToneLutR[x] =
            (UCHAR)(output10 > 255UL ? 255UL : output10);
    }
    KeMemoryBarrier();
    InterlockedExchange(&Device->FactoryTuningInitialized, 1);
}

/*
 * AV99: reproduce the final luma adaptation measured from this tablet's
 * stock Android front-camera preview.  The points are paired Windows AV96
 * and Android quantiles from the same OV8856 scene:
 *   0->0, 27->100, 93->174, 151->209, 255->255.
 *
 * Apply the luma delta equally to RGB.  Qualcomm LTM saturation control
 * deliberately avoids multiplying nonlinear RGB chroma when shadows are
 * boosted; an additive luma delta keeps skin hue stable and avoids the pale
 * cyan face produced by the earlier per-channel stretch.
 */
static UCHAR
AvRearAndroidTone8(_In_ ULONG Value)
{
    ULONG output;

    if (Value >= 255UL) {
        return 255U;
    }
    if (Value <= 12UL) {
        output = (Value * 42UL + 6UL) / 12UL;
    } else if (Value <= 30UL) {
        output = 42UL +
            ((Value - 12UL) * 72UL + 9UL) / 18UL;
    } else if (Value <= 64UL) {
        output = 114UL +
            ((Value - 30UL) * 65UL + 17UL) / 34UL;
    } else {
        output = 179UL +
            ((Value - 64UL) * 76UL + 95UL) / 191UL;
    }
    return (UCHAR)(output > 255UL ? 255UL : output);
}

static UCHAR
AvFrontAndroidTone8(_In_ ULONG Value)
{
    ULONG output;

    if (Value >= 255UL) {
        return 255U;
    }
    if (Value <= 27UL) {
        output = (Value * 100UL + 13UL) / 27UL;
    } else if (Value <= 93UL) {
        output = 100UL +
            ((Value - 27UL) * 74UL + 33UL) / 66UL;
    } else if (Value <= 151UL) {
        output = 174UL +
            ((Value - 93UL) * 35UL + 29UL) / 58UL;
    } else {
        output = 209UL +
            ((Value - 151UL) * 46UL + 52UL) / 104UL;
    }
    return (UCHAR)(output > 255UL ? 255UL : output);
}

static __forceinline ULONG
AvFrontPixelLuma(_In_ ULONG Pixel)
{
    ULONG red = (Pixel >> 16) & 0xFFUL;
    ULONG green = (Pixel >> 8) & 0xFFUL;
    ULONG blue = Pixel & 0xFFUL;

    return (54UL * red + 183UL * green + 19UL * blue + 128UL) >> 8;
}

/*
 * Luma noise reduction, temporal luma filtering and edge-protected unsharp on
 * the 640x480 colour grid, written into RefineBuffer for the 2x output pass.
 *
 * Every filter this pipeline had before worked on chroma only, so the grain
 * that dominates a dim frame passed straight through and nothing put detail
 * back.  The 5-tap local mean does double duty: it is what a flat pixel is
 * pulled towards and it is the blur the high-pass is taken against, so the two
 * cancel in noise-only areas and the sharpen can only fire on an edge the
 * denoiser chose to keep.
 */
static VOID
AvFrontRefineLuma(
    _Inout_ PAV_DEVICE_CONTEXT Device,
    _In_ ULONG NoiseQ10)
{
    const PULONG source = Device->NoiseBuffer;
    PULONG destination = Device->RefineBuffer;
    PUSHORT history = Device->LumaHistory;
    PUSHORT previousRow;
    PUSHORT currentRow;
    PUSHORT nextRow;
    ULONG denoiseQ10;
    ULONG temporalQ10;
    ULONG sharpenQ10;
    ULONG y;
    ULONG x;

    if (source == NULL || destination == NULL || history == NULL) {
        return;
    }
    denoiseQ10 = 256UL + ((NoiseQ10 * 320UL) >> 10);
    temporalQ10 = 256UL + ((NoiseQ10 * 320UL) >> 10);
    sharpenQ10 = 384UL + (((1024UL - NoiseQ10) * 256UL) >> 10);
    previousRow = &Device->LumaRows[0][0];
    currentRow = &Device->LumaRows[1][0];
    nextRow = &Device->LumaRows[2][0];
    for (x = 0; x < AV_COLOR_WIDTH; ++x) {
        const USHORT luma =
            (USHORT)AvFrontPixelLuma(source[x]);

        previousRow[x] = luma;
        currentRow[x] = luma;
    }
    for (y = 0; y < AV_COLOR_HEIGHT; ++y) {
        const ULONG rowBase = y * AV_COLOR_WIDTH;
        const PULONG row = source + rowBase;
        PULONG out = destination + rowBase;
        PUSHORT historyRow = history + rowBase;

        if (y + 1UL < AV_COLOR_HEIGHT) {
            const PULONG below = row + AV_COLOR_WIDTH;

            for (x = 0; x < AV_COLOR_WIDTH; ++x) {
                nextRow[x] = (USHORT)AvFrontPixelLuma(below[x]);
            }
        } else {
            for (x = 0; x < AV_COLOR_WIDTH; ++x) {
                nextRow[x] = currentRow[x];
            }
        }
        for (x = 0; x < AV_COLOR_WIDTH; ++x) {
            ULONG center = currentRow[x];
            const ULONG left = x != 0UL ? currentRow[x - 1UL] : center;
            const ULONG right = x + 1UL < AV_COLOR_WIDTH ?
                currentRow[x + 1UL] : center;
            const ULONG up = previousRow[x];
            const ULONG down = nextRow[x];
            ULONG gradient = center > left ?
                center - left : left - center;
            ULONG delta = center > right ?
                center - right : right - center;
            ULONG mean;
            ULONG flatQ10;
            ULONG weight;
            LONG smoothed;
            ULONG temporal;
            ULONG difference;
            LONG refined;
            LONG highPass;
            LONG adjustment;

            if (delta > gradient) gradient = delta;
            delta = center > up ? center - up : up - center;
            if (delta > gradient) gradient = delta;
            delta = center > down ? center - down : down - center;
            if (delta > gradient) gradient = delta;
            /* umi spatial-pass principle: reject isolated outliers before averaging.
             * Only dim scenes; coherent edges and moving detail keep their original values. */
            if (NoiseQ10>=512) {
                ULONG low=min(min(left,right),min(up,down));
                ULONG high=max(max(left,right),max(up,down));
                if (low>center && low-center>12) center=low;
                else if (center>high && center-high>12) center=high;
            }
            mean = (left + right + up + down +
                center * 4UL + 4UL) >> 3;
            /* AV_LUMA_EDGE_LUMA8 * 2 maps onto Q10 in one shift. */
            flatQ10 = gradient >= AV_LUMA_EDGE_LUMA8 * 2UL ? 0UL :
                (AV_LUMA_EDGE_LUMA8 * 2UL - gradient) << 4;
            weight = (denoiseQ10 * flatQ10) >> 10;
            smoothed = (LONG)center +
                ((((LONG)mean - (LONG)center) * (LONG)weight) >> 10);
            difference = (ULONG)(smoothed > (LONG)historyRow[x] ?
                smoothed - (LONG)historyRow[x] :
                (LONG)historyRow[x] - smoothed);
            temporal = difference >= AV_LUMA_MOTION_EDGE_LUMA8 ? 0UL :
                (AV_LUMA_MOTION_EDGE_LUMA8 - difference) << 6;
            temporal = (temporalQ10 * temporal) >> 10;
            refined = smoothed +
                ((((LONG)historyRow[x] - smoothed) *
                    (LONG)temporal) >> 10);
            highPass = refined - (LONG)mean;
            adjustment = (highPass * (LONG)sharpenQ10) >> 10;
            if (adjustment > (LONG)AV_LUMA_DETAIL_CLAMP) {
                adjustment = (LONG)AV_LUMA_DETAIL_CLAMP;
            } else if (adjustment < -(LONG)AV_LUMA_DETAIL_CLAMP) {
                adjustment = -(LONG)AV_LUMA_DETAIL_CLAMP;
            }
            refined += adjustment;
            if (refined < 0) refined = 0;
            if (refined > 255) refined = 255;
            historyRow[x] = (USHORT)refined;
            out[x] = AvFrontAddLumaDetail(
                row[x], (LONG)refined - (LONG)center);
        }
        {
            PUSHORT sliding = previousRow;

            previousRow = currentRow;
            currentRow = nextRow;
            nextRow = sliding;
        }
    }
}

static VOID
AvFrontBuildAndroidDeltaLut(
    _Inout_ PAV_DEVICE_CONTEXT Device,
    _Out_writes_(256) UCHAR *DeltaLut)
{
    ULONG strengthQ10 = (ULONG)InterlockedCompareExchange(
        &Device->AndroidLtmStrengthQ10, 0, 0);
    ULONG i;

    /* A neutral half-strength first frame avoids a dark or bright flash. */
    if (InterlockedCompareExchange(
            &Device->AndroidLtmInitialized, 0, 0) == 0) {
        strengthQ10 = 512UL;
    }
    for (i = 0; i < 256UL; ++i) {
        ULONG full = Device->Rear ? AvRearAndroidTone8(i) : AvFrontAndroidTone8(i);

        DeltaLut[i] = (UCHAR)(
            ((full - i) * strengthQ10 + 512UL) / 1024UL);
    }
}

static __forceinline ULONG
AvFrontApplyAndroidTonePixel(
    _In_ ULONG Pixel,
    _In_reads_(256) const UCHAR *DeltaLut)
{
    ULONG red = (Pixel >> 16) & 0xFFUL;
    ULONG green = (Pixel >> 8) & 0xFFUL;
    ULONG blue = Pixel & 0xFFUL;
    ULONG delta = DeltaLut[AvFrontPixelLuma(Pixel)];

    red += delta;
    green += delta;
    blue += delta;
    if (red > 255UL) red = 255UL;
    if (green > 255UL) green = 255UL;
    if (blue > 255UL) blue = 255UL;
    return 0xFF000000UL | (red << 16) | (green << 8) | blue;
}

static __forceinline ULONG
AvFrontApplyFastTemporalChroma(
    _In_ PAV_DEVICE_CONTEXT Device,
    _In_ ULONG Pixel,
    _In_ ULONG Index,
    _In_ ULONG Divisor,
    _Inout_ PULONG Accepted)
{
    ULONG previousPixel;
    ULONG currentR;
    ULONG currentG;
    ULONG currentB;
    ULONG previousR;
    ULONG previousG;
    ULONG previousB;
    LONG deltaG;

    if (Divisor == 0UL || Device->RgbBuffer == NULL) {
        return Pixel;
    }
    previousPixel = Device->RgbBuffer[Index];
    currentR = (Pixel >> 16) & 0xFFUL;
    currentG = (Pixel >> 8) & 0xFFUL;
    currentB = Pixel & 0xFFUL;
    previousR = (previousPixel >> 16) & 0xFFUL;
    previousG = (previousPixel >> 8) & 0xFFUL;
    previousB = previousPixel & 0xFFUL;
    deltaG = (LONG)currentG - (LONG)previousG;
    if (deltaG > (LONG)AV_DENOISE_EDGE_THRESHOLD ||
        deltaG < -(LONG)AV_DENOISE_EDGE_THRESHOLD) {
        return Pixel;
    }
    if (Divisor == 2UL) {
        currentR = (currentR + previousR + 1) >> 1;
        currentG = (currentG * 3 + previousG + 2) >> 2;
        currentB = (currentB + previousB + 1) >> 1;
    } else {
        currentR = (currentR * 3 + previousR + 2) >> 2;
        currentB = (currentB * 3 + previousB + 2) >> 2;
    }
    *Accepted += 1UL;
    return 0xFF000000UL | ((ULONG)currentR << 16) |
        ((ULONG)currentG << 8) | (ULONG)currentB;
}

static VOID
AvFrontUpdateAndroidLtm(
    _Inout_ PAV_DEVICE_CONTEXT Device,
    _In_reads_(256) const ULONG *Histogram,
    _In_ ULONG SampleCount)
{
    ULONG highTarget;
    ULONG cumulative = 0;
    ULONG p95 = 255UL;
    ULONG targetStrengthQ10;
    ULONG strengthQ10;
    ULONG i;

    if (SampleCount == 0UL) {
        return;
    }
    highTarget = (SampleCount * 95UL + 99UL) / 100UL;
    for (i = 0; i < 256UL; ++i) {
        cumulative += Histogram[i];
        if (cumulative >= highTarget) {
            p95 = i;
            break;
        }
    }
    if (p95 <= AV_FRONT_ANDROID_LTM_DARK_END) {
        targetStrengthQ10 = 1024UL;
    } else if (p95 >= AV_FRONT_ANDROID_LTM_BRIGHT_START) {
        targetStrengthQ10 = 0UL;
    } else {
        targetStrengthQ10 =
            ((AV_FRONT_ANDROID_LTM_BRIGHT_START - p95) * 1024UL + 37UL) /
            (AV_FRONT_ANDROID_LTM_BRIGHT_START -
             AV_FRONT_ANDROID_LTM_DARK_END);
    }
    strengthQ10 = (ULONG)InterlockedCompareExchange(
        &Device->AndroidLtmStrengthQ10, 0, 0);
    if (InterlockedCompareExchange(
            &Device->AndroidLtmInitialized, 1, 0) == 0) {
        strengthQ10 = targetStrengthQ10;
    } else if (targetStrengthQ10 > strengthQ10 +
               AV_FRONT_ANDROID_LTM_STEP_Q10) {
        strengthQ10 += AV_FRONT_ANDROID_LTM_STEP_Q10;
    } else if (strengthQ10 > targetStrengthQ10 +
               AV_FRONT_ANDROID_LTM_STEP_Q10) {
        strengthQ10 -= AV_FRONT_ANDROID_LTM_STEP_Q10;
    } else {
        strengthQ10 = targetStrengthQ10;
    }
    InterlockedExchange(
        &Device->AndroidLtmStrengthQ10, (LONG)strengthQ10);
    InterlockedExchange(&Device->AndroidLtmP95, (LONG)p95);
}

/*
 * The stock Qualcomm preview path enables both ANR10 chroma filtering and
 * TF10 temporal filtering.  Keep luma from the current frame (so motion and
 * detail do not trail), but apply a small edge-aware spatial/temporal filter
 * to the two chroma differences in low light.  This specifically removes the
 * coloured Bayer-cell blocks which become visible after the Android LTM lift.
 */
static VOID
AvFrontApplyLowLightDenoise(_Inout_ PAV_DEVICE_CONTEXT Device)
{
    ULONG p95;
    ULONG targetStrengthQ10;
    ULONG strengthQ10;
    ULONG temporalAccepted = 0;
    PULONG source;
    PULONG destination;
    PULONG previous;
    ULONG x;
    ULONG y;

    if (Device == NULL || Device->CaptureBuffer == NULL ||
        Device->NoiseBuffer == NULL) {
        return;
    }
    p95 = (ULONG)InterlockedCompareExchange(
        &Device->AndroidLtmP95, 0, 0);
    if (p95 <= AV_FRONT_DENOISE_FULL_P95) {
        targetStrengthQ10 = 1024UL;
    } else if (p95 >= AV_FRONT_DENOISE_OFF_P95) {
        targetStrengthQ10 = 0UL;
    } else {
        targetStrengthQ10 =
            ((AV_FRONT_DENOISE_OFF_P95 - p95) * 1024UL + 48UL) /
            (AV_FRONT_DENOISE_OFF_P95 - AV_FRONT_DENOISE_FULL_P95);
    }
    strengthQ10 = (ULONG)InterlockedCompareExchange(
        &Device->DenoiseStrengthQ10, 0, 0);
    if (strengthQ10 == 0UL || targetStrengthQ10 == 0UL) {
        strengthQ10 = targetStrengthQ10;
    } else if (targetStrengthQ10 > strengthQ10 + 128UL) {
        strengthQ10 += 128UL;
    } else if (strengthQ10 > targetStrengthQ10 + 128UL) {
        strengthQ10 -= 128UL;
    } else {
        strengthQ10 = targetStrengthQ10;
    }
    InterlockedExchange(
        &Device->DenoiseStrengthQ10, (LONG)strengthQ10);
    if (strengthQ10 == 0UL) {
        InterlockedExchange(&Device->DenoiseTemporalAccepted, 0);
        return;
    }

    source = Device->CaptureBuffer;
    destination = Device->NoiseBuffer;
    previous = InterlockedCompareExchange(
        &Device->PublishedReal, 0, 0) != 0 ? Device->RgbBuffer : NULL;
    RtlCopyMemory(destination, source, AV_RGB_FRAME_BYTES);
    for (y = 1UL; y + 1UL < AV_OUTPUT_HEIGHT; ++y) {
        for (x = 1UL; x + 1UL < AV_OUTPUT_WIDTH; ++x) {
            ULONG index = y * AV_OUTPUT_WIDTH + x;
            ULONG center = source[index];
            ULONG centerY = AvFrontPixelLuma(center);
            LONG centerCr = (LONG)((center >> 16) & 0xFFUL) - (LONG)centerY;
            LONG centerCb = (LONG)(center & 0xFFUL) - (LONG)centerY;
            LONG sumCr = centerCr * 4;
            LONG sumCb = centerCb * 4;
            LONG weight = 4;
            const LONG offsets[4] = {
                -1, 1, -(LONG)AV_OUTPUT_WIDTH, (LONG)AV_OUTPUT_WIDTH
            };
            ULONG neighbour;
            LONG filteredCr;
            LONG filteredCb;
            LONG outCr;
            LONG outCb;
            LONG outR;
            LONG outG;
            LONG outB;

            for (neighbour = 0; neighbour < RTL_NUMBER_OF(offsets);
                 ++neighbour) {
                ULONG pixel = source[(LONG)index + offsets[neighbour]];
                ULONG pixelY = AvFrontPixelLuma(pixel);
                LONG deltaY = (LONG)pixelY - (LONG)centerY;

                if (deltaY < 0) deltaY = -deltaY;
                if ((ULONG)deltaY <= AV_DENOISE_EDGE_THRESHOLD) {
                    sumCr += (LONG)((pixel >> 16) & 0xFFUL) -
                        (LONG)pixelY;
                    sumCb += (LONG)(pixel & 0xFFUL) - (LONG)pixelY;
                    weight += 1;
                }
            }
            if (previous != NULL) {
                ULONG pixel = previous[index];
                ULONG pixelY = AvFrontPixelLuma(pixel);
                LONG deltaY = (LONG)pixelY - (LONG)centerY;

                if (deltaY < 0) deltaY = -deltaY;
                if ((ULONG)deltaY <= AV_DENOISE_EDGE_THRESHOLD) {
                    sumCr += 2 * ((LONG)((pixel >> 16) & 0xFFUL) -
                        (LONG)pixelY);
                    sumCb += 2 * ((LONG)(pixel & 0xFFUL) -
                        (LONG)pixelY);
                    weight += 2;
                    temporalAccepted += 1;
                }
            }
            filteredCr = sumCr / weight;
            filteredCb = sumCb / weight;
            outCr = (centerCr * (LONG)(1024UL - strengthQ10) +
                     filteredCr * (LONG)strengthQ10 + 512) / 1024;
            outCb = (centerCb * (LONG)(1024UL - strengthQ10) +
                     filteredCb * (LONG)strengthQ10 + 512) / 1024;
            outR = (LONG)centerY + outCr;
            outB = (LONG)centerY + outCb;
            outG = (LONG)centerY - (54 * outCr + 19 * outCb) / 183;
            if (outR < 0) outR = 0;
            if (outG < 0) outG = 0;
            if (outB < 0) outB = 0;
            if (outR > 255) outR = 255;
            if (outG > 255) outG = 255;
            if (outB > 255) outB = 255;
            destination[index] = 0xFF000000UL |
                ((ULONG)outR << 16) | ((ULONG)outG << 8) | (ULONG)outB;
        }
    }
    Device->CaptureBuffer = destination;
    Device->NoiseBuffer = source;
    InterlockedExchange(
        &Device->DenoiseTemporalAccepted, (LONG)temporalAccepted);
}

static ULONG
AvCcmPositionForReference(_In_ ULONG Reference)
{
    static const USHORT positionsQ10[AV_FACTORY_AWB_REFS] = {
        4096, 4096, 3072, 2048, 1024,
        1024, 1024, 0, 0, 0
    };

    return positionsQ10[
        Reference < AV_FACTORY_AWB_REFS ?
            Reference : AV_FACTORY_AWB_REFS - 1UL];
}

static __forceinline ULONG
AvPackFactoryPixel(
    _In_ PAV_DEVICE_CONTEXT Device,
    _In_ ULONG RawR,
    _In_ ULONG RawG,
    _In_ ULONG RawB,
    _In_ ULONG CellIndex,
    _In_ ULONG GainR,
    _In_ ULONG GainB,
    _In_reads_(9) const LONG *Matrix)
{
    ULONG r = Device->LinearLut[RawR];
    ULONG g = Device->LinearLut[RawG];
    ULONG b = Device->LinearLut[RawB];
    ULONG lscR = Device->FactoryBaseLscR[CellIndex];
    ULONG lscG = Device->FactoryBaseLscG[CellIndex];
    ULONG lscB = Device->FactoryBaseLscB[CellIndex];
    LONG correctedR;
    LONG correctedG;
    LONG correctedB;
    UCHAR outR;
    UCHAR outG;
    UCHAR outB;

    r = (r * lscR + 512UL) >> 10;
    g = (g * lscG + 512UL) >> 10;
    b = (b * lscB + 512UL) >> 10;
    r = (r * GainR + 512UL) >> 10;
    b = (b * GainB + 512UL) >> 10;

    correctedR =
        Matrix[0] * (LONG)r + Matrix[1] * (LONG)g +
        Matrix[2] * (LONG)b;
    correctedG =
        Matrix[3] * (LONG)r + Matrix[4] * (LONG)g +
        Matrix[5] * (LONG)b;
    correctedB =
        Matrix[6] * (LONG)r + Matrix[7] * (LONG)g +
        Matrix[8] * (LONG)b;
    correctedR >>= 12;
    correctedG >>= 12;
    correctedB >>= 12;
    if (correctedR < 0) correctedR = 0;
    if (correctedG < 0) correctedG = 0;
    if (correctedB < 0) correctedB = 0;
    if (correctedR > 1023) correctedR = 1023;
    if (correctedG > 1023) correctedG = 1023;
    if (correctedB > 1023) correctedB = 1023;
    outR = Device->ToneLutR[(ULONG)correctedR];
    outG = Device->ToneLutR[(ULONG)correctedG];
    outB = Device->ToneLutR[(ULONG)correctedB];
    return 0xFF000000UL |
        ((ULONG)outR << 16) |
        ((ULONG)outG << 8) |
        (ULONG)outB;
}

//
// The captured OV8856 frame is BGGR. Convert and scale directly to the
// preview in the PASSIVE_LEVEL capture work item. RGB32 is a
// bottom-up DIB. Native row order compensates for the elish sensor mount.
//
static VOID
AvBayerBggrToRgb32Scaled(
    _Inout_ PAV_DEVICE_CONTEXT Device,
    _In_reads_(RawWidth * RawHeight) const USHORT *Raw,
    _Out_writes_(OutputWidth * OutputHeight) PULONG Rgb,
    _In_ ULONG RawWidth,
    _In_ ULONG RawHeight,
    _In_ ULONG OutputWidth,
    _In_ ULONG OutputHeight,
    _Out_ PULONG DynamicBlack,
    _Out_ PULONG DynamicWhite)
{
    ULONGLONG sumR = 0, sumG = 0, sumB = 0;
    ULONGLONG countR = 0, countG = 0, countB = 0;
    ULONG gainR = AV_GAIN_ONE, gainB = AV_GAIN_ONE;
    ULONG rawMinimum = MAXUSHORT;
    ULONG rawMaximum = 0;
    ULONG rawNonZero = 0;
    ULONG histogram[256];
    ULONG androidHistogram[256];
    UCHAR androidDeltaLut[256];
    ULONG androidSampleCount = 0;
    ULONG cumulative;
    ULONG sampleTotal;
    ULONG lowTarget;
    ULONG highTarget;
    ULONG percentileLow = 0;
    ULONG percentileHigh = 255;
    BOOLEAN percentileLowFound = FALSE;
    ULONG black;
    ULONG white;
    ULONG sampleMean;
    ULONG normalizedMean;
    ULONG liftQ10;
    ULONG targetLiftQ10;
    ULONGLONG scaleR;
    ULONGLONG scaleG;
    ULONGLONG scaleB;
    ULONG sourceStepXQ16;
    ULONG sourceStepYQ16;
    ULONG meanR;
    ULONG meanG;
    ULONG meanB;
    ULONG rgQ14;
    ULONG bgQ14;
    ULONG bestReference = 0;
    ULONGLONG bestDistance = MAXULONGLONG;
    ULONG reference;
    ULONG targetCcmPositionQ10;
    ULONG ccmPositionQ10;
    ULONG lowerMatrix;
    ULONG matrixWeightQ10;
    LONG matrix[9];
    ULONG x, y;
    ULONG denoiseDivisor = 0;
    ULONG denoiseSpatialAccepted = 0;
    ULONG denoiseTemporalAccepted = 0;
    BOOLEAN packedPreview = RawWidth == 640UL && RawHeight == 960UL;
    LARGE_INTEGER stageFrequency;
    LARGE_INTEGER stageStarted;
    LARGE_INTEGER stageStopped;
    ULONGLONG stageTicks;
    ULONGLONG stageUs;

    stageStarted = KeQueryPerformanceCounter(&stageFrequency);
    AvInitializeFactoryLsc(Device);
    RtlZeroMemory(histogram, sizeof(histogram));
    RtlZeroMemory(androidHistogram, sizeof(androidHistogram));
    AvFrontBuildAndroidDeltaLut(Device, androidDeltaLut);
    if (InterlockedCompareExchange(&Device->PublishedReal, 0, 0) != 0) {
        ULONG p95 = (ULONG)InterlockedCompareExchange(
            &Device->AndroidLtmP95, 0, 0);

        if (p95 <= AV_FRONT_DENOISE_FULL_P95) {
            denoiseDivisor = 2UL;
            InterlockedExchange(&Device->DenoiseStrengthQ10, 1024);
        } else if (p95 < AV_FRONT_DENOISE_OFF_P95) {
            denoiseDivisor = 4UL;
            InterlockedExchange(&Device->DenoiseStrengthQ10, 512);
        } else {
            /*
             * Android ANR10 does not switch chroma filtering off in bright
             * scenes.  Keep its mild 3:1 two-cell chroma blend active while
             * retaining the exact green-edge guard, so Bayer colour speckle
             * is removed without softening green/luma detail.
             */
            denoiseDivisor = 4UL;
            InterlockedExchange(&Device->DenoiseStrengthQ10, 512);
        }
    }

    if (packedPreview) {
        const ULONG *packed = (const ULONG *)Raw;

        for (y = 0; y < AV_COLOR_HEIGHT; y += 8UL) {
            for (x = 0; x < AV_COLOR_WIDTH; x += 8UL) {
                ULONG value = packed[y * AV_COLOR_WIDTH + x];
                ULONG b = (value & 0xFFUL) << 2;
                ULONG g0 = ((value >> 8) & 0xFFUL) << 2;
                ULONG g1 = ((value >> 16) & 0xFFUL) << 2;
                ULONG r = ((value >> 24) & 0xFFUL) << 2;

                if (b < rawMinimum) rawMinimum = b;
                if (g0 < rawMinimum) rawMinimum = g0;
                if (g1 < rawMinimum) rawMinimum = g1;
                if (r < rawMinimum) rawMinimum = r;
                if (b > rawMaximum) rawMaximum = b;
                if (g0 > rawMaximum) rawMaximum = g0;
                if (g1 > rawMaximum) rawMaximum = g1;
                if (r > rawMaximum) rawMaximum = r;
                if (b != 0) rawNonZero += 1;
                if (g0 != 0) rawNonZero += 1;
                if (g1 != 0) rawNonZero += 1;
                if (r != 0) rawNonZero += 1;
                sumB += b;
                sumG += g0;
                sumG += g1;
                sumR += r;
                histogram[b >> 2] += 1;
                histogram[g0 >> 2] += 1;
                histogram[g1 >> 2] += 1;
                histogram[r >> 2] += 1;
                countB += 1;
                countG += 2;
                countR += 1;
            }
        }
    } else {
        for (y = 0; y + 1UL < RawHeight; y += 8UL) {
            for (x = 0; x + 1UL < RawWidth; x += 8UL) {
                ULONG b = Raw[y * RawWidth + x];
                ULONG g0 = Raw[y * RawWidth + x + 1UL];
                ULONG g1 = Raw[(y + 1UL) * RawWidth + x];
                ULONG r = Raw[(y + 1UL) * RawWidth + x + 1UL];

                if (b < rawMinimum) rawMinimum = b;
                if (g0 < rawMinimum) rawMinimum = g0;
                if (g1 < rawMinimum) rawMinimum = g1;
                if (r < rawMinimum) rawMinimum = r;
                if (b > rawMaximum) rawMaximum = b;
                if (g0 > rawMaximum) rawMaximum = g0;
                if (g1 > rawMaximum) rawMaximum = g1;
                if (r > rawMaximum) rawMaximum = r;
                if (b != 0) rawNonZero += 1;
                if (g0 != 0) rawNonZero += 1;
                if (g1 != 0) rawNonZero += 1;
                if (r != 0) rawNonZero += 1;
                sumB += b;
                sumG += g0;
                sumG += g1;
                sumR += r;
                histogram[(b >> 2) > 255UL ? 255UL : (b >> 2)] += 1;
                histogram[(g0 >> 2) > 255UL ? 255UL : (g0 >> 2)] += 1;
                histogram[(g1 >> 2) > 255UL ? 255UL : (g1 >> 2)] += 1;
                histogram[(r >> 2) > 255UL ? 255UL : (r >> 2)] += 1;
                countB += 1;
                countG += 2;
                countR += 1;
            }
        }
    }
    InterlockedExchange(&Device->RawMinimum, (LONG)rawMinimum);
    InterlockedExchange(&Device->RawMaximum, (LONG)rawMaximum);
    sampleMean = (ULONG)((sumR + sumG + sumB) /
        (countR + countG + countB));
    InterlockedExchange(&Device->RawMean, (LONG)sampleMean);
    InterlockedExchange(&Device->RawNonZero, (LONG)rawNonZero);
    InterlockedExchange(
        &Device->RawSampleCount,
        (LONG)(countR + countG + countB));
    InterlockedExchange(
        &Device->RawFirst0, ((const volatile LONG *)Raw)[0]);
    InterlockedExchange(
        &Device->RawFirst1, ((const volatile LONG *)Raw)[1]);
    sampleTotal = (ULONG)(countR + countG + countB);
    lowTarget = sampleTotal / 200UL;
    if (lowTarget == 0UL) {
        lowTarget = 1UL;
    }
    /* Preserve the small face/window highlight population. */
    highTarget = (sampleTotal * 999UL + 999UL) / 1000UL;
    cumulative = 0;
    for (x = 0; x < RTL_NUMBER_OF(histogram); ++x) {
        cumulative += histogram[x];
        if (!percentileLowFound && cumulative >= lowTarget) {
            percentileLow = x;
            percentileLowFound = TRUE;
        }
        if (cumulative >= highTarget) {
            percentileHigh = x;
            break;
        }
    }
    black = percentileLow * 4UL;
    black = black > 8UL ? black - 8UL : 0UL;
    white = percentileHigh * 4UL + 19UL;
    if (white > 1023UL) {
        white = 1023UL;
    }
    if (white <= black + 32UL) {
        white = black + 32UL;
        if (white > 1023UL) {
            black = 991UL;
            white = 1023UL;
        }
    }
    InterlockedExchange(&Device->PercentileBlack, (LONG)(percentileLow * 4UL));
    InterlockedExchange(&Device->PercentileWhite, (LONG)(percentileHigh * 4UL + 3UL));
    *DynamicBlack = black;
    *DynamicWhite = white;

    if (countR != 0 && countG != 0 &&
        (sumG / countG) > black &&
        (sumR / countR) > black) {
        gainR = (ULONG)((((sumG / countG) - black) * AV_GAIN_ONE) /
                        ((sumR / countR) - black));
    }
    if (countB != 0 && countG != 0 &&
        (sumG / countG) > black &&
        (sumB / countB) > black) {
        gainB = (ULONG)((((sumG / countG) - black) * AV_GAIN_ONE) /
                        ((sumB / countB) - black));
    }
    if (gainR < 512UL) gainR = 512UL;
    if (gainR > 4096UL) gainR = 4096UL;
    if (gainB < 512UL) gainB = 512UL;
    if (gainB > 4096UL) gainB = 4096UL;

    if (InterlockedCompareExchange(
            &Device->ToneInitialized, 1, 0) == 0) {
        InterlockedExchange(&Device->StableBlack, (LONG)black);
        InterlockedExchange(&Device->StableWhite, (LONG)white);
        InterlockedExchange(&Device->StableGainR, (LONG)gainR);
        InterlockedExchange(&Device->StableGainB, (LONG)gainB);
    } else {
        ULONG previousBlack =
            (ULONG)InterlockedCompareExchange(
                &Device->StableBlack, 0, 0);
        ULONG previousWhite =
            (ULONG)InterlockedCompareExchange(
                &Device->StableWhite, 0, 0);
        ULONG previousGainR =
            (ULONG)InterlockedCompareExchange(
                &Device->StableGainR, 0, 0);
        ULONG previousGainB =
            (ULONG)InterlockedCompareExchange(
                &Device->StableGainB, 0, 0);

        black = (previousBlack * 7UL + black + 4UL) / 8UL;
        if (white > previousWhite) {
            white = (previousWhite * 3UL + white + 2UL) / 4UL;
        } else {
            white = (previousWhite * 15UL + white + 8UL) / 16UL;
        }
        gainR = (previousGainR * 7UL + gainR + 4UL) / 8UL;
        gainB = (previousGainB * 7UL + gainB + 4UL) / 8UL;
        if (white <= black + 8UL) {
            white = black + 8UL;
        }
        InterlockedExchange(&Device->StableBlack, (LONG)black);
        InterlockedExchange(&Device->StableWhite, (LONG)white);
        InterlockedExchange(&Device->StableGainR, (LONG)gainR);
        InterlockedExchange(&Device->StableGainB, (LONG)gainB);
    }
    *DynamicBlack = black;
    *DynamicWhite = white;
    normalizedMean = sampleMean > black ?
        (ULONG)(((ULONGLONG)(sampleMean - black) * 255ULL) /
            (ULONGLONG)(white - black)) :
        0UL;
    /*
     * Use a continuous, rate-limited shadow lift.  The earlier integer
     * one/two/three-pass switch produced a large brightness discontinuity
     * whenever the normalized RAW mean crossed 32 or 64.  Q10 interpolation
     * keeps the same monotonic highlight-safe curve without the visible
     * exposure pumping.  Limit motion to 1/64 pass per physical frame.
     */
    if (normalizedMean <= 24UL) {
        targetLiftQ10 = 2560UL;
    } else if (normalizedMean >= 72UL) {
        targetLiftQ10 = 1024UL;
    } else {
        targetLiftQ10 = 1024UL +
            ((72UL - normalizedMean) * 1536UL + 24UL) / 48UL;
    }
    liftQ10 = (ULONG)InterlockedCompareExchange(
        &Device->StableLiftQ10, 0, 0);
    if (liftQ10 == 0UL) {
        liftQ10 = targetLiftQ10;
    } else if (targetLiftQ10 > liftQ10 + 16UL) {
        liftQ10 += 16UL;
    } else if (liftQ10 > targetLiftQ10 + 16UL) {
        liftQ10 -= 16UL;
    } else {
        liftQ10 = targetLiftQ10;
    }
    InterlockedExchange(&Device->StableLiftQ10, (LONG)liftQ10);
    InterlockedExchange(
        &Device->ToneLiftPasses, (LONG)((liftQ10 + 512UL) >> 10));
    scaleG = (255ULL << 16) / (ULONGLONG)(white - black);
    scaleR = (scaleG * gainR) / AV_GAIN_ONE;
    scaleB = (scaleG * gainB) / AV_GAIN_ONE;
    sourceStepXQ16 = packedPreview ? 0UL :
        (ULONG)(((ULONGLONG)(RawWidth - 2UL) << 16) /
            AV_COLOR_WIDTH);
    sourceStepYQ16 = packedPreview ? 0UL :
        (ULONG)(((ULONGLONG)(RawHeight - 2UL) << 16) /
            AV_COLOR_HEIGHT);
    /*
     * Android factory AWB uses a calibrated neutral locus instead of
     * gray-world. Match the measured RAW R/G and B/G ratios to the exact
     * sensor reference points, then rate-limit both AWB and CCM movement.
     */
    meanR = countR != 0 ? (ULONG)(sumR / countR) : 0UL;
    meanG = countG != 0 ? (ULONG)(sumG / countG) : 0UL;
    meanB = countB != 0 ? (ULONG)(sumB / countB) : 0UL;
    if (meanG > AV_FACTORY_BLACK_LEVEL &&
        meanR > AV_FACTORY_BLACK_LEVEL &&
        meanB > AV_FACTORY_BLACK_LEVEL) {
        rgQ14 =
            ((meanR - AV_FACTORY_BLACK_LEVEL) << 14) /
            (meanG - AV_FACTORY_BLACK_LEVEL);
        bgQ14 =
            ((meanB - AV_FACTORY_BLACK_LEVEL) << 14) /
            (meanG - AV_FACTORY_BLACK_LEVEL);
    } else {
        rgQ14 = FACTORY(AwbRefQ14)[2][0];
        bgQ14 = FACTORY(AwbRefQ14)[2][1];
    }
    InterlockedExchange(&Device->AwbRgQ14, (LONG)rgQ14);
    InterlockedExchange(&Device->AwbBgQ14, (LONG)bgQ14);
    bestDistance = (ULONGLONG)-1;
    for (reference = 0;
         reference < AV_FACTORY_AWB_REFS;
         ++reference) {
        LONGLONG deltaR =
            (LONGLONG)rgQ14 -
            FACTORY(AwbRefQ14)[reference][0];
        LONGLONG deltaB =
            (LONGLONG)bgQ14 -
            FACTORY(AwbRefQ14)[reference][1];
        ULONGLONG distance =
            (ULONGLONG)(deltaR * deltaR) +
            (ULONGLONG)(deltaB * deltaB);

        if (distance < bestDistance) {
            bestDistance = distance;
            bestReference = reference;
        }
    }
    gainR = FACTORY(MwbGainQ10)[bestReference][0];
    gainB = FACTORY(MwbGainQ10)[bestReference][1];
    if (Device->Rear==CAMERA_DEPTH) {
        /* No Hi556 CCM on this hardware. Use measured neutral plus bounded
         * gray-world adaptation. Never apply either OmniVision CCM. */
        gainR=ELISH_DEPTH_R_GAIN*ELISH_DEPTH_R_REF/max(4096u,rgQ14);
        gainB=ELISH_DEPTH_B_GAIN*ELISH_DEPTH_B_REF/max(4096u,bgQ14);
        gainR=min(2600u,max(1350u,gainR));
        gainB=min(2400u,max(1100u,gainB));
    } else if (Device->Rear) {
        /* Blend only near the measured illuminant, preserving factory
         * calibrations for other illuminants. Distance is in Q14. */
        ULONG d=(ULONG)(abs((LONG)rgQ14-(LONG)ELISH_REAR_R_REF)+abs((LONG)bgQ14-(LONG)ELISH_REAR_B_REF));
        ULONG w=min(2048u,d);
        gainR=(gainR*953UL+500UL)/1000UL;
        gainB=(gainB*1067UL+500UL)/1000UL;
        gainR=(ELISH_REAR_R_GAIN*(2048-w)+gainR*w+1024)/2048;
        gainB=(ELISH_REAR_B_GAIN*(2048-w)+gainB*w+1024)/2048;
    } else {
        gainR = (gainR * 967UL + 500UL) / 1000UL;
        gainB = (gainB * 927UL + 500UL) / 1000UL;
    }
    if (gainR < 768UL) gainR = 768UL;
    if (gainR > 4096UL) gainR = 4096UL;
    if (gainB < 768UL) gainB = 768UL;
    if (gainB > 4096UL) gainB = 4096UL;
    {
        ULONG previousR = (ULONG)InterlockedCompareExchange(
            &Device->StableFactoryGainR, 0, 0);
        ULONG previousB = (ULONG)InterlockedCompareExchange(
            &Device->StableFactoryGainB, 0, 0);

        if (previousR != 0UL) {
            gainR = (previousR * 7UL + gainR + 4UL) / 8UL;
            gainB = (previousB * 7UL + gainB + 4UL) / 8UL;
        }
        InterlockedExchange(
            &Device->StableFactoryGainR, (LONG)gainR);
        InterlockedExchange(
            &Device->StableFactoryGainB, (LONG)gainB);
    }
    targetCcmPositionQ10 =
        AvCcmPositionForReference(bestReference);
    ccmPositionQ10 = (ULONG)InterlockedCompareExchange(
        &Device->StableCcmPosQ10, 0, 0);
    if (ccmPositionQ10 == 0UL) {
        ccmPositionQ10 = targetCcmPositionQ10;
    } else {
        ccmPositionQ10 =
            (ccmPositionQ10 * 7UL +
             targetCcmPositionQ10 + 4UL) / 8UL;
    }
    InterlockedExchange(
        &Device->StableCcmPosQ10, (LONG)ccmPositionQ10);
    lowerMatrix = ccmPositionQ10 >> 10;
    matrixWeightQ10 = ccmPositionQ10 & 1023UL;
    if (lowerMatrix >= AV_FACTORY_CCM_COUNT - 1UL) {
        lowerMatrix = AV_FACTORY_CCM_COUNT - 2UL;
        matrixWeightQ10 = 1024UL;
    }
    for (x = 0; x < RTL_NUMBER_OF(matrix); ++x) {
        matrix[x] = Device->Rear==CAMERA_DEPTH ? (x%4==0 ? 4096 : 0) : (LONG)(
            ((LONGLONG)FACTORY(CcmQ12)[lowerMatrix][x] *
                 (1024UL - matrixWeightQ10) +
             (LONGLONG)FACTORY(CcmQ12)[lowerMatrix + 1UL][x] *
                 matrixWeightQ10) >> 10);
    }
    black = AV_FACTORY_BLACK_LEVEL;
    white = 1023UL;
    *DynamicBlack = black;
    *DynamicWhite = white;
    InterlockedExchange(
        &Device->PercentileBlack, AV_FACTORY_BLACK_LEVEL);
    InterlockedExchange(&Device->PercentileWhite, 1023);
    InterlockedExchange(&Device->StableBlack, AV_FACTORY_BLACK_LEVEL);
    InterlockedExchange(&Device->StableWhite, 1023);
    InterlockedExchange(&Device->StableGainR, (LONG)gainR);
    InterlockedExchange(&Device->StableGainB, (LONG)gainB);
    InterlockedExchange(&Device->StableLiftQ10, 0);
    InterlockedExchange(&Device->ToneLiftPasses, 0);
    InterlockedExchange(
        &Device->StableAwbRefQ10, (LONG)(bestReference << 10));
    for (x = 0; x < AV_COLOR_WIDTH; ++x) {
        Device->SourceXMap[x] = (USHORT)(
            ((ULONGLONG)x * sourceStepXQ16) >> 16);
        Device->SourceXMap[x] &= (USHORT)~1U;
    }
    for (y = 0; y < AV_COLOR_HEIGHT; ++y) {
        Device->SourceYMap[y] = (USHORT)(
            ((ULONGLONG)y * sourceStepYQ16) >> 16);
        Device->SourceYMap[y] &= (USHORT)~1U;
    }
    stageStopped = KeQueryPerformanceCounter(NULL);
    stageTicks = (ULONGLONG)(
        stageStopped.QuadPart - stageStarted.QuadPart);
    stageUs = stageFrequency.QuadPart > 0 ?
        (stageTicks * 1000000ULL) /
            (ULONGLONG)stageFrequency.QuadPart : 0ULL;
    InterlockedExchange(
        &Device->AnalysisDurationUs,
        (LONG)(stageUs > MAXLONG ? MAXLONG : stageUs));
    stageStarted = KeQueryPerformanceCounter(NULL);

    if (packedPreview) {
        const ULONG *packed = (const ULONG *)Raw;

        for (y = 0; y < AV_COLOR_HEIGHT; ++y) {
            PULONG destination = Device->NoiseBuffer +
                (y * AV_COLOR_WIDTH);
            for (x = 0; x < AV_COLOR_WIDTH; ++x) {
                ULONG basePixel;
                ULONG value = packed[y * AV_COLOR_WIDTH + x];
                ULONG rawB = value & 0xFFUL;
                ULONG g0 = ((value >> 8) & 0xFFUL) << 2;
                ULONG g1 = ((value >> 16) & 0xFFUL) << 2;
                ULONG rawR = (value >> 24) & 0xFFUL;
                ULONG gIndex = (g0 + g1 + 1UL) >> 1;
                ULONG rIndex;
                ULONG bIndex;

                /*
                 * Qualcomm ANR10 on this tablet uses a two-pixel chroma
                 * bilateral filter and an 8-bit Y-derivative threshold of
                 * 20.  Fuse its cheapest useful equivalent into the Bayer
                 * decode: preserve this cell's green/luma and blend only R/B
                 * with the adjacent cell when the local green edge is below
                 * that exact Android threshold.  No previous-frame RGB read
                 * and no second full-frame pass are needed.
                 */
                if (denoiseDivisor != 0UL && x + 1UL < AV_COLOR_WIDTH) {
                    ULONG nextValue = packed[y * AV_COLOR_WIDTH + x + 1UL];
                    ULONG nextG0 = (nextValue >> 8) & 0xFFUL;
                    ULONG nextG1 = (nextValue >> 16) & 0xFFUL;
                    ULONG currentG8 = ((g0 + g1 + 4UL) >> 3);
                    ULONG nextG8 = (nextG0 + nextG1 + 1UL) >> 1;
                    ULONG greenDelta = currentG8 > nextG8 ?
                        currentG8 - nextG8 : nextG8 - currentG8;

                    if (greenDelta <= AV_DENOISE_SPATIAL_EDGE_RAW8) {
                        ULONG nextB = nextValue & 0xFFUL;
                        ULONG nextR = (nextValue >> 24) & 0xFFUL;

                        if (denoiseDivisor == 2UL) {
                            rawR = (rawR + nextR + 1UL) >> 1;
                            rawB = (rawB + nextB + 1UL) >> 1;
                        } else {
                            rawR = (rawR * 3UL + nextR + 2UL) >> 2;
                            rawB = (rawB * 3UL + nextB + 2UL) >> 2;
                        }
                        denoiseSpatialAccepted += 1UL;
                    }
                }
                rIndex = rawR << 2;
                bIndex = rawB << 2;

                basePixel = AvPackFactoryPixel(
                    Device,
                    rIndex,
                    gIndex,
                    bIndex,
                    y * AV_COLOR_WIDTH + x,
                    gainR,
                    gainB,
                    matrix);
                if ((x & 63UL) == 0UL) {
                    androidHistogram[AvFrontPixelLuma(basePixel)] += 1UL;
                    androidSampleCount += 1UL;
                }
                basePixel = AvFrontApplyAndroidTonePixel(
                    basePixel, androidDeltaLut);
                basePixel = AvFrontApplyFastTemporalChroma(
                    Device,
                    basePixel,
                    (y * 2UL + 1UL) * AV_OUTPUT_WIDTH +
                        ((AV_COLOR_WIDTH - 1UL - x) * 2UL + 1UL),
                    denoiseDivisor,
                    &denoiseTemporalAccepted);
                destination[AV_COLOR_WIDTH - 1UL - x] = basePixel;
            }
        }
    } else {
        for (y = 0; y < AV_COLOR_HEIGHT; ++y) {
            ULONG sourceY = Device->SourceYMap[y];
            const USHORT *row0 = Raw + sourceY * RawWidth;
            const USHORT *row1 = row0 + RawWidth;
            PULONG destination = Device->NoiseBuffer +
                (y * AV_COLOR_WIDTH);

            for (x = 0; x < AV_COLOR_WIDTH; ++x) {
                ULONG basePixel;
                ULONG sourceX = Device->SourceXMap[x];
                USHORT r, g, b;
                ULONG rIndex;
                ULONG gIndex;
                ULONG bIndex;
                b = row0[sourceX];
                g = AvAverage2(
                    row0[sourceX + 1UL], row1[sourceX]);
                r = row1[sourceX + 1UL];
                /*
                 * Interpolate R/B to the centre of this BGGR Bayer cell.
                 * Using the two corner photosites directly shifts red and
                 * blue in opposite directions and creates cyan/magenta rims.
                 */
                if (sourceX >= 2UL && sourceY >= 2UL &&
                    sourceX + 2UL < RawWidth &&
                    sourceY + 2UL < RawHeight) {
                    const USHORT *rowUpR = Raw +
                        (sourceY - 1UL) * RawWidth;
                    const USHORT *rowDownB = Raw +
                        (sourceY + 2UL) * RawWidth;
                    r = (USHORT)(((ULONG)r + row1[sourceX - 1UL] +
                        rowUpR[sourceX + 1UL] +
                        rowUpR[sourceX - 1UL] + 2UL) >> 2);
                    b = (USHORT)(((ULONG)b + row0[sourceX + 2UL] +
                        rowDownB[sourceX] +
                        rowDownB[sourceX + 2UL] + 2UL) >> 2);
                }
                if (denoiseDivisor != 0UL &&
                    sourceX + 3UL < RawWidth) {
                    ULONG nextG = AvAverage2(
                        row0[sourceX + 3UL], row1[sourceX + 2UL]);
                    ULONG greenDelta = (ULONG)g > nextG ?
                        (ULONG)g - nextG : nextG - (ULONG)g;

                    if (greenDelta <=
                        AV_DENOISE_SPATIAL_EDGE_RAW8 * 4UL) {
                        ULONG nextB = row0[sourceX + 2UL];
                        ULONG nextR = row1[sourceX + 3UL];

                        if (denoiseDivisor == 2UL) {
                            r = (USHORT)(((ULONG)r + nextR + 1UL) >> 1);
                            b = (USHORT)(((ULONG)b + nextB + 1UL) >> 1);
                        } else {
                            r = (USHORT)(((ULONG)r * 3UL + nextR + 2UL) >> 2);
                            b = (USHORT)(((ULONG)b * 3UL + nextB + 2UL) >> 2);
                        }
                        denoiseSpatialAccepted += 1UL;
                    }
                }
                rIndex = r < AV_RAW_LUT_SIZE ?
                    (ULONG)r : AV_RAW_LUT_SIZE - 1UL;
                gIndex = g < AV_RAW_LUT_SIZE ?
                    (ULONG)g : AV_RAW_LUT_SIZE - 1UL;
                bIndex = b < AV_RAW_LUT_SIZE ?
                    (ULONG)b : AV_RAW_LUT_SIZE - 1UL;
                basePixel = AvPackFactoryPixel(
                    Device,
                    rIndex,
                    gIndex,
                    bIndex,
                    y * AV_COLOR_WIDTH + x,
                    gainR,
                    gainB,
                    matrix);
                if ((x & 63UL) == 0UL) {
                    androidHistogram[AvFrontPixelLuma(basePixel)] += 1UL;
                    androidSampleCount += 1UL;
                }
                basePixel = AvFrontApplyAndroidTonePixel(
                    basePixel, androidDeltaLut);
                basePixel = AvFrontApplyFastTemporalChroma(
                    Device,
                    basePixel,
                    (y * 2UL + 1UL) * AV_OUTPUT_WIDTH +
                        ((AV_COLOR_WIDTH - 1UL - x) * 2UL + 1UL),
                    denoiseDivisor,
                    &denoiseTemporalAccepted);
                destination[AV_COLOR_WIDTH - 1UL - x] = basePixel;
            }
        }
    }
    AvFrontUpdateAndroidLtm(
        Device, androidHistogram, androidSampleCount);
    stageStopped = KeQueryPerformanceCounter(NULL);
    stageTicks = (ULONGLONG)(
        stageStopped.QuadPart - stageStarted.QuadPart);
    stageUs = stageFrequency.QuadPart > 0 ?
        (stageTicks * 1000000ULL) /
            (ULONGLONG)stageFrequency.QuadPart : 0ULL;
    InterlockedExchange(
        &Device->ColorDurationUs,
        (LONG)(stageUs > MAXLONG ? MAXLONG : stageUs));
    stageStarted = KeQueryPerformanceCounter(NULL);
    {
        ULONG p95 = (ULONG)InterlockedCompareExchange(
            &Device->AndroidLtmP95, 0, 0);
        ULONG noiseQ10;

        if (p95 <= AV_FRONT_DENOISE_FULL_P95) {
            noiseQ10 = 1024UL;
        } else if (p95 >= AV_FRONT_DENOISE_OFF_P95) {
            noiseQ10 = 0UL;
        } else {
            noiseQ10 =
                ((AV_FRONT_DENOISE_OFF_P95 - p95) * 1024UL + 48UL) /
                (AV_FRONT_DENOISE_OFF_P95 - AV_FRONT_DENOISE_FULL_P95);
        }
        AvFrontRefineLuma(Device, noiseQ10);
    }
    stageStopped = KeQueryPerformanceCounter(NULL);
    stageTicks = (ULONGLONG)(
        stageStopped.QuadPart - stageStarted.QuadPart);
    stageUs = stageFrequency.QuadPart > 0 ?
        (stageTicks * 1000000ULL) /
            (ULONGLONG)stageFrequency.QuadPart : 0ULL;
    InterlockedExchange(
        &Device->RefineDurationUs,
        (LONG)(stageUs > MAXLONG ? MAXLONG : stageUs));
    stageStarted = KeQueryPerformanceCounter(NULL);
    AvFrontUpscaleWithBayerDetail(
        Device,
        Raw,
        RawWidth,
        RawHeight,
        Device->RefineBuffer != NULL ?
            Device->RefineBuffer : Device->NoiseBuffer,
        Rgb,
        TRUE);
    stageStopped = KeQueryPerformanceCounter(NULL);
    stageTicks = (ULONGLONG)(
        stageStopped.QuadPart - stageStarted.QuadPart);
    stageUs = stageFrequency.QuadPart > 0 ?
        (stageTicks * 1000000ULL) /
            (ULONGLONG)stageFrequency.QuadPart : 0ULL;
    InterlockedExchange(
        &Device->UpscaleDurationUs,
        (LONG)(stageUs > MAXLONG ? MAXLONG : stageUs));
    InterlockedExchange(
        &Device->DenoiseTemporalAccepted,
        (LONG)denoiseTemporalAccepted);
}
