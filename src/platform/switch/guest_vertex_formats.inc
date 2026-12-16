    if (scrap_native_vtx_formats) {
        uint32_t last[3];
        if (scrap_guest_vertex_formats(ecx, ebp, esp + 0x10, last)) {
            eax = last[0];
            ebx = last[1];
            esi = last[2];
            ecx += 64;
            edx = 16;
            goto loc_002ADFBF;
        }
    }
