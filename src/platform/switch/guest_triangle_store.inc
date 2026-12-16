    if (scrap_native_triangle_store) {
        uint32_t result[6];
        if (scrap_guest_triangle_store(esp, ebp, esi, edi, eax, ecx, edx, result)) {
            eax = result[0];
            ebx = result[1];
            ecx = result[2];
            edx = result[3];
            esi = result[4];
            ebp = result[5];
            _cf = 0;
            _fa = eax;
            if (eax) goto loc_001E2C77;
            goto loc_001E33DD;
        }
    }
