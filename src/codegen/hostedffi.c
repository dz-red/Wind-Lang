// SPDX-License-Identifier: GPL-3.0-only

#include "codegen/hostedffi.h"

static int scalar_callback(const Stmt *s) {
    if (s->as.func.owner_type < 0) return 0;
    WType result = s->as.func.result_type;
    if (result != WT_INT && result != WT_FRAC && result != WT_VOID) return 0;
    for (int i = 0; i < s->as.func.nparams; i++) {
        WType arg = s->as.func.params[i].resolved;
        if (arg != WT_INT && arg != WT_FRAC) return 0;
    }
    return 1;
}

static void emit_callback(FILE *o, const HostedFfiEmitter *ffi, const Stmt *s, int id, int retained) {
    if (!scalar_callback(s)) return;
    int returns = s->as.func.result_type != WT_VOID;
    const char *type = ffi->ctype(s->as.func.result_type);
    if (retained) fprintf(o, "static _Thread_local WindFfiSubscription *_wind_cb_saved_%d;\n", id);
    else fprintf(o, "static _Thread_local int _wind_cb_active_%d;\n", id);
    fprintf(o, "__attribute__((unused)) static %s _wind_cb_%s%d(", type, retained ? "retained_" : "", id);
    if (!s->as.func.nparams) fputs("void", o);
    for (int i = 0; i < s->as.func.nparams; i++)
        fprintf(o, "%s%s _arg%d", i ? ", " : "", ffi->ctype(s->as.func.params[i].resolved), i);
    fputs(") {\n", o);
    if (retained)
        fprintf(o, "    WindFfiSubscription *_sub = _wind_cb_saved_%d;\n    wind_ffi_callback_enter(_sub);\n", id);
    else
        fprintf(o, "    if (!_wind_cb_active_%d) { fputs(\"Wind: C callback called outside its native call or on another thread\\n\", stderr); exit(EXIT_FAILURE); }\n", id);
    if (ffi->program->threads) fputs("    int wind$parked = wind_native_callback_enter();\n", o);
    fputs("    int _old_floor = _wind_cb_floor;\n    _wind_cb_floor = _wt_depth;\n    ", o);
    if (returns) fprintf(o, "%s _result = ", type);
    fprintf(o, "_wind$function%u(", s->symbol);
    for (int i = 0; i < s->as.func.nparams; i++) fprintf(o, "%s_arg%d", i ? ", " : "", i);
    fputs(");\n    _wt_depth = _wind_cb_floor;\n    _wind_cb_floor = _old_floor;\n", o);
    if (ffi->program->threads) fputs("    wind_native_callback_leave(wind$parked);\n", o);
    if (retained) fputs("    wind_ffi_callback_leave(_sub);\n", o);
    if (returns) fputs("    return _result;\n", o);
    fputs("}\n", o);
}

static int subscriptions(const Program *program, const WindCSubscription *wanted, FILE *declarations) {
    int id = 0;
    for (int i = 0; i < program->nnative; i++) {
        const WindCSubscription *sub = program->native_imports[i].api->subscriptions;
        for (; sub; sub = sub->next, id++) {
            if (sub == wanted) return id;
            if (declarations)
                fprintf(declarations, "static _Thread_local WindFfiSubscription _wind_sub_%d __attribute__((unused));\n", id);
        }
    }
    return -1;
}

void wind_emit_hosted_callbacks(FILE *o, const HostedFfiEmitter *ffi, int retained) {
    if (retained) subscriptions(ffi->program, NULL, o);
    int id = 0;
    for (int i = 0; i < ffi->program->body.n; i++) {
        const Stmt *s = ffi->program->body.items[i];
        if (s->kind != ST_FUNC) continue;
        emit_callback(o, ffi, s, id, 0);
        if (retained) emit_callback(o, ffi, s, id, 1);
        id++;
    }
}

static void emit_buffer_length(FILE *o, const HostedFfiEmitter *ffi, const Expr *e,
                               const WindCFunction *binding, const int *arg_index, unsigned sources) {
    int i = 0;
    while (!(sources & (1u << i))) i++;
    sources &= ~(1u << i);
    if (sources) fputs("_wind_shared_length(", o);
    if (binding->args[i] == TK_KW_STR) {
        fprintf(o, "strlen(wind$ffi%d)", i);
    } else {
        const Expr *array = e->as.call.args[arg_index[i]];
        fputs("sizeof(", o);
        ffi->expression(o, array);
        fputc(')', o);
        if (!wind_c_byte_buffer(binding->args[i])) {
            fputs(" / sizeof((", o);
            ffi->expression(o, array);
            fputs(")[0])", o);
        }
    }
    if (sources) {
        fputs(", ", o);
        emit_buffer_length(o, ffi, e, binding, arg_index, sources);
        fputc(')', o);
    }
}

static void emit_out_result(FILE *o, const WindCFunction *binding, unsigned type) {
    const char *symbol = binding->symbol;
    const char *close = wind_c_resource_close(binding->result_resource);
    /* Даже частичный результат проходит проверку уникального владельца. */
    fprintf(o, "; if (wind$status) { if (wind$out) { "
               "WindFfiHandle wind$partial = wind_ffi_open(wind$out, %u, \"%s\"); "
               "(void)wind_ffi_take(wind$partial, %u, \"%s\"); "
               "(void)(%s)(wind$out); wind_ffi_retire(wind$partial); } "
               "wind_ffi_out_failed(wind$status, \"%s\"); } "
               "WindFfiHandle _wind_cb_result = wind_ffi_open(wind$out, %u, \"%s\")",
            type, symbol, type, symbol, close, symbol, type, symbol);
}

int wind_emit_hosted_c_call(FILE *o, const HostedFfiEmitter *ffi, const Expr *e, const HostedBindingCall *resolved) {
    const WindCFunction *binding = &resolved->function;
    const HostedBindingPlan *plan = &resolved->plan;
    const int *arg_index = plan->arg_index, *callback = plan->callback;
    const unsigned *source_buffers = plan->source_buffers;
    int sub = binding->subscription ? subscriptions(ffi->program, binding->subscription, NULL) : -1;
    if (binding->subscription && sub < 0) return 0;
    int out_handle = binding->out_handle;
    int wrapped = plan->has_callback || plan->has_resources || sub >= 0 || out_handle;
    int returns = plan->result_type != WT_VOID;
    fputs("({ ", o);
    for (int a = 0; a < e->as.call.nargs; a++)
        for (int i = 0; i < binding->nargs; i++) {
            if (arg_index[i] != a || callback[i] >= 0) continue;
            fprintf(o, "__auto_type wind$ffi%d = (", i);
            ffi->expression(o, e->as.call.args[a]);
            fputs("); ", o);
        }
    if (wrapped) {
        for (int i = 0; i < binding->nargs; i++) {
            if (!binding->arg_resources[i]) continue;
            WType type = plan->arg_types[i];
            fprintf(o, "void *_wind_ptr_%d = wind_ffi_%s(wind$ffi%d, %u, \"%s\"); ",
                    i, binding->consumes_resource ? "take" : "pin", i, (unsigned)type, binding->symbol);
            if (!binding->consumes_resource)
                fprintf(o, "WIND_CLEANUP(wind$borrow%d, wind_ffi_unpin_guard, &wind$ffi%d); ", i, i);
        }
        if (sub >= 0) {
            if (binding->stops_subscription)
                fprintf(o, "wind_ffi_unsubscribe(&_wind_sub_%d, \"%s\"); ", sub, binding->symbol);
            else
                fprintf(o, "wind_ffi_subscribe(&_wind_sub_%d, &_wind_cb_saved_%d, \"%s\"); ", sub, callback[0], binding->symbol);
        } else {
            for (int i = 0; i < binding->nargs; i++)
                if (callback[i] >= 0) fprintf(o, "++_wind_cb_active_%d; ", callback[i]);
        }
        if (returns && !out_handle) fputs("__auto_type _wind_cb_result = ", o);
    }
    if (out_handle)
        fprintf(o, "struct %s *wind$out = NULL; int wind$status = ", binding->arg_pointers[out_handle - 1].tag);
    if (binding->discard_result) fputs("(void)", o);
    if (binding->result_resource && !out_handle) fputs("wind_ffi_open(", o);
    if (binding->copy_string) fputs("_wind_copy_cstr(", o);
    if (ffi->program->threads)
        fprintf(o, "WIND_NATIVE_%s(%d, ", returns || out_handle ? "VALUE" : "VOID", binding->serialized);
    fprintf(o, "(%s)(", binding->symbol);
    for (int i = 0; i < binding->nargs; i++) {
        if (i) fputs(", ", o);
        if (source_buffers[i]) {
            const char *check = binding->args[i] == TK_KW_INT ? "_wind_buffer_length" :
                                binding->args[i] == TK_TYPE_U32 ? "_wind_buffer_uint_length" : NULL;
            if (check) fprintf(o, "%s(", check);
            emit_buffer_length(o, ffi, e, binding, arg_index, source_buffers[i]);
            if (check) fputc(')', o);
        } else if (callback[i] >= 0) {
            fprintf(o, "_wind_cb_%s%d", sub >= 0 ? "retained_" : "", callback[i]);
        } else if (binding->arg_resources[i]) {
            fprintf(o, "_wind_ptr_%d", i);
        } else if (binding->args[i] == TK_C_RESOURCE_OUT) {
            fputs("&wind$out", o);
        } else if (binding->args[i] == TK_C_NULL_CSTR_OUT) {
            fputs("NULL", o);
        } else {
            if (binding->args[i] == TK_C_UCHAR_BUFFER) fputs("(unsigned char *)", o);
            if (binding->args[i] == TK_C_CONST_UCHAR_BUFFER) fputs("(const unsigned char *)", o);
            fprintf(o, "wind$ffi%d", i);
        }
    }
    fputc(')', o);
    if (ffi->program->threads) fputc(')', o);
    if (out_handle) {
        emit_out_result(o, binding, (unsigned)plan->result_type);
    } else if (binding->result_resource) {
        WType type = plan->result_type;
        fprintf(o, ", %u, \"%s\")", (unsigned)type, binding->symbol);
    }
    if (binding->copy_string) fprintf(o, ", \"%s\")", binding->symbol);
    if (wrapped) {
        fputs("; ", o);
        if (sub >= 0) {
            fprintf(o, "wind_ffi_%s(&_wind_sub_%d); ",
                    binding->stops_subscription ? "unsubscribed" : "subscribed", sub);
        } else {
            for (int i = 0; i < binding->nargs; i++)
                if (callback[i] >= 0) fprintf(o, "--_wind_cb_active_%d; ", callback[i]);
        }
        if (binding->consumes_resource) for (int i = 0; i < binding->nargs; i++)
            if (binding->arg_resources[i]) fprintf(o, "wind_ffi_retire(wind$ffi%d); ", i);
        if (e->consumed_resource) fprintf(o, "wind$local%u.id = 0; ", e->consumed_resource);
        fputs(returns ? "_wind_cb_result; })" : " (void)0; })", o);
    } else fputs("; })", o);
    return 1;
}
