import subprocess,sys
B='/m/firmware/lvgl-js-bindings/src/bindings_lv.cpp'; C='/m/firmware/lvgl-js-bindings/src/jsvm_core.cpp'
M=[
("sync close in apply_props",B,"  if (p.hidden.given && p.hidden.v) close_list_out_of_sight();\n",""),
("sync close in tabview_select",B,"  lv_tabview_set_active(obj, held, LV_ANIM_OFF);\n  close_list_out_of_sight();\n","  lv_tabview_set_active(obj, held, LV_ANIM_OFF);\n"),
("close at the end of a pass",B,"void jsvm_follow_open_list() {\n  close_list_out_of_sight();\n","void jsvm_follow_open_list() {\n"),
("pump does not follow",C,"  jsvm_follow_open_list();  // after","  // after"),
("no hand-over of the focus",B,"    in->pointer.last_pressed = g_open;\n",""),
("hand-over under a finger",B,"|| in->state != LV_INDEV_STATE_RELEASED) continue;",") continue;"),
("no DEFOCUSED to the old one",B,"    if (last) lv_obj_send_event(last, LV_EVENT_DEFOCUSED, in);\n",""),
("another open list stays",B,"      if (g_open && !was_open) dropdown_close(g_open);\n",""),
("DELETE leaves g_open",B,"  if (code == LV_EVENT_DELETE && obj == g_open) g_open = nullptr;\n",""),
("muted read after the other closed",B,"    if (muted || (code","    if (obj == g_muted || (code"),
("let_go ends no press",B,"== obj) end_press(in);","== obj) {}"),
("let_go also of a finger that is up",B,"    if (down && in->pointer.act_obj && whole_of","    if (in->pointer.act_obj && whole_of"),
("let_go leaves a thrown list",B,"in->pointer.scroll_obj == list) lv_indev_reset(in, list);","in->pointer.scroll_obj == list) {}"),
("close is not muted",B,"  g_muted = obj;\n  lv_dropdown_close(obj);","  lv_dropdown_close(obj);"),
("open is not muted",B,"  g_muted = obj;\n  lv_dropdown_open(obj);\n  g_muted = nullptr;\n  list_hold","  lv_dropdown_open(obj);\n  list_hold"),
("open when open",B,"  if (obj == g_open || lv_obj_has_state(obj, LV_STATE_DISABLED) ||","  if (lv_obj_has_state(obj, LV_STATE_DISABLED) ||"),
("open when disabled",B,"  if (obj == g_open || lv_obj_has_state(obj, LV_STATE_DISABLED) ||","  if (obj == g_open ||"),
("open when out of sight",B," || !dropdown_in_sight(obj)) return;",") return;\n  lv_obj_update_layout(obj);"),
("no layout in in_sight",B,"  lv_obj_update_layout(obj);\n  lv_obj_t *screen = lv_obj_get_screen(obj);\n  lv_area_t seen","  lv_obj_t *screen = lv_obj_get_screen(obj);\n  lv_area_t seen"),
("hidden is in sight",B,"    if (lv_obj_has_flag(in, LV_OBJ_FLAG_HIDDEN) || !lv_area","    if (!lv_area"),
("clipping ignored",B,"|| !lv_area_intersect(&seen, &seen, &in->coords)) return false;",") return false;"),
("the screen's edge ignored",B," && lv_area_intersect(&seen, &seen, &screen->coords);",";"),
("the screen's hidden flag ignored",B,"  return !lv_obj_has_flag(screen, LV_OBJ_FLAG_HIDDEN) && ","  return "),
("the screen's scroll counts",B,"  if (obj == g_open) lv_area_move(&seen,","  if (false) lv_area_move(&seen,"),
("scroll compared with 0",B,"      g_open_scroll = {lv_obj","      if (false) g_open_scroll = {lv_obj"),
("no hold on the screen",B,"  lv_dropdown_open(obj);\n  g_muted = nullptr;\n  list_hold_on_screen(obj);","  lv_dropdown_open(obj);\n  g_muted = nullptr;"),
("open asks for no room",B,"  if (!jsvm_lvgl_room(ctx, JsvmLvglUse::kChange)) return JS_EXCEPTION;\n  dropdown_open(obj);","  dropdown_open(obj);"),
("close asks for room",B,"  if (obj == g_open) dropdown_close(obj);\n  return JS_Dup","  if (!jsvm_lvgl_room(ctx, JsvmLvglUse::kChange)) return JS_EXCEPTION;\n  if (obj == g_open) dropdown_close(obj);\n  return JS_Dup"),
("disabled leaves it open",B,"  if (obj == g_open) dropdown_close(obj);\n}","}"),
("no check of the kind in open",B,'''    return JS_ThrowTypeError(ctx, "open() only works on lv.dropdown widgets");''','''    return JS_DupValue(ctx, this_val);'''),
("unheard cancel of a closed one",B,"    if (muted || (code == LV_EVENT_CANCEL && !was_open)) return;","    if (muted) return;"),
]
S="test_props test_ownership test_lvgl_memory test_remote".split()
def sh(c): return subprocess.run(c,shell=True,capture_output=True,text=True,errors='replace')
only=sys.argv[1:]
for name,f,a,b in M:
    if only and not any(o in name for o in only): continue
    s=open(f).read()
    if s.count(a)!=1: print("BAD",s.count(a),name,flush=True); continue
    open(f,'w').write(s.replace(a,b))
    r=sh("cmake --build /tmp/bm -j --target "+" ".join(S))
    if r.returncode: print("NOBUILD",name,[l for l in r.stdout.split('\n') if 'error' in l][:2],flush=True)
    else:
        out=[]
        import time
        ps=[(t,subprocess.Popen(f"cd /m/firmware/host-test; exec timeout 600 /tmp/bm/{t} > /tmp/mut_{t}.log 2>&1",shell=True)) for t in S]
        while ps and not out:
            time.sleep(.5)
            for t,p in ps[:]:
                if p.poll() is None: continue
                ps.remove((t,p))
                if p.returncode:
                    fl=[l for l in open(f"/tmp/mut_{t}.log",errors="replace").read().split("\n") if l.startswith('FAIL') or 'ERROR: Addr' in l or 'runtime error' in l]
                    out.append(f"{t}:{len(fl)} {fl[0][:170] if fl else 'exit '+str(p.returncode)}")
        for t,p in ps: p.kill(); p.wait()
        print("killed  " if out else "SURVIVED",name,"|"," || ".join(out[:2]),flush=True)
    open(f,'w').write(s)
