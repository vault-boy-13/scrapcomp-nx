    {
        RecompMmx last[8];
        if (scrap_guest_index_copy(esi, edi, ecx, last)) {
            mm0 = last[0]; mm1 = last[1]; mm2 = last[2]; mm3 = last[3];
            mm4 = last[4]; mm5 = last[5]; mm6 = last[6]; mm7 = last[7];
            esi += ecx * 64;
            edi += ecx * 64;
            ecx = 0;
            goto loc_002A9021;
        }
    }
