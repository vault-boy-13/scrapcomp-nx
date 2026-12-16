    if (scrap_native_d3d_matrix && scrap_d3d_matrix_ram(esp)) {
        RecompXmm result[6];
        const uint32_t destination = MEM32(esp + 4);
        if (scrap_d3d_matrix(destination, eax, ecx, result)) {
            xmm0 = result[0];
            xmm1 = result[1];
            xmm2 = result[2];
            xmm3 = result[3];
            xmm4 = result[4];
            xmm5 = result[5];
            ecx = destination;
            if (scrap_hitch_trace) ++scrap_native_d3d_matrix_hits;
            goto loc_002AB3F0_return;
        }
    }
