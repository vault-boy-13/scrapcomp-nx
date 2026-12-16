    if (MEM8(esp + 0x13)) {
        scrap_gpu_skin_count_shadow(ebp);
    } else if (MEM8(esp + 0x12) && !MEM32(0x439020) && MEM32(edi + 0xC)) {
        skin_draw_payload = scrap_gpu_skin_prepare((uint8_t *)(uintptr_t)g_xbox_mem_offset,
            MEM32(esp + 0x14), esi, MEM32(edi + 0x28), MEM32(edi + 0x94),
            MEM32(MEM32(esp + 0x30) + 4), ebp);
        if (skin_draw_payload) goto loc_00242A49;
    }
