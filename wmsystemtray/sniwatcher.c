/* wmsystemtray - StatusNotifierWatcher service
 * Copyright © 2026  Reedman27
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/* Programs announce their tray icons to the StatusNotifierWatcher, a single
 * well-known service on the session bus. Desktop environments provide one;
 * Window Maker does not, so wmsystemtray runs it in-process while it is the
 * tray. If another watcher is already running, this file stays idle and
 * sni.c registers with that one as a host instead.
 *
 * The watcher keeps the list of registered items, removes items whose
 * program leaves the bus (NameOwnerChanged, forwarded from sni.c), answers
 * property queries, and emits the Registered/Unregistered signals for any
 * other hosts that may be listening.
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sni.h"

struct wreg {
    char *id;           /* "service/path", the form other watchers use too */
    char *service;      /* bus name part of id */
    char *owner;        /* unique name of the program that registered it */
    struct wreg *next;
};

static Bool ours = False;
static struct wreg *regs = NULL;

static const char introspection[] =
    DBUS_INTROSPECT_1_0_XML_DOCTYPE_DECL_NODE
    "<node>\n"
    " <interface name='" SNI_WATCHER_IFACE "'>\n"
    "  <method name='RegisterStatusNotifierItem'><arg name='service' type='s' direction='in'/></method>\n"
    "  <method name='RegisterStatusNotifierHost'><arg name='service' type='s' direction='in'/></method>\n"
    "  <property name='RegisteredStatusNotifierItems' type='as' access='read'/>\n"
    "  <property name='IsStatusNotifierHostRegistered' type='b' access='read'/>\n"
    "  <property name='ProtocolVersion' type='i' access='read'/>\n"
    "  <signal name='StatusNotifierItemRegistered'><arg type='s'/></signal>\n"
    "  <signal name='StatusNotifierItemUnregistered'><arg type='s'/></signal>\n"
    "  <signal name='StatusNotifierHostRegistered'/>\n"
    "  <signal name='StatusNotifierHostUnregistered'/>\n"
    " </interface>\n"
    " <interface name='" DBUS_INTERFACE_PROPERTIES "'>\n"
    "  <method name='Get'><arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='out'/></method>\n"
    "  <method name='GetAll'><arg type='s' direction='in'/><arg type='a{sv}' direction='out'/></method>\n"
    " </interface>\n"
    " <interface name='" DBUS_INTERFACE_INTROSPECTABLE "'>\n"
    "  <method name='Introspect'><arg type='s' direction='out'/></method>\n"
    " </interface>\n"
    "</node>\n";

static void emit(const char *member, const char *arg){
    DBusMessage *sig = dbus_message_new_signal(SNI_WATCHER_PATH, SNI_WATCHER_IFACE, member);
    if(!sig) return;
    if(arg) dbus_message_append_args(sig, DBUS_TYPE_STRING, &arg, DBUS_TYPE_INVALID);
    dbus_connection_send(sni_bus, sig, NULL);
    dbus_message_unref(sig);
}

static void reply_and_free(DBusMessage *call, DBusMessage *reply){
    (void)call;
    if(reply){
        dbus_connection_send(sni_bus, reply, NULL);
        dbus_message_unref(reply);
    }
}

static void free_reg(struct wreg *r){
    free(r->id); free(r->service); free(r->owner); free(r);
}

/* Append one property value, wrapped in a variant, to iter. */
static Bool append_prop(DBusMessageIter *iter, const char *name){
    DBusMessageIter var, arr;
    if(!strcmp(name, "RegisteredStatusNotifierItems")){
        if(!dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "as", &var)) return False;
        dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "s", &arr);
        for(struct wreg *r = regs; r; r = r->next)
            dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &r->id);
        dbus_message_iter_close_container(&var, &arr);
    } else if(!strcmp(name, "IsStatusNotifierHostRegistered")){
        // We are a host ourselves, for as long as we own the watcher name.
        dbus_bool_t b = TRUE;
        if(!dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "b", &var)) return False;
        dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &b);
    } else if(!strcmp(name, "ProtocolVersion")){
        dbus_int32_t v = 0;
        if(!dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "i", &var)) return False;
        dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &v);
    } else {
        return False;
    }
    dbus_message_iter_close_container(iter, &var);
    return True;
}

static DBusMessage *register_item(DBusMessage *msg){
    const char *arg, *sender = dbus_message_get_sender(msg);
    char *service, *path;

    if(!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &arg, DBUS_TYPE_INVALID) ||
       !sni_split_service(arg, sender, &service, &path))
        return dbus_message_new_error(msg, DBUS_ERROR_INVALID_ARGS, "Invalid service name or object path");

    size_t len = strlen(service) + strlen(path) + 1;
    char *id = malloc(len);
    if(!id){
        free(service); free(path);
        return dbus_message_new_error(msg, DBUS_ERROR_NO_MEMORY, "Out of memory");
    }
    snprintf(id, len, "%s%s", service, path);
    free(path);

    for(struct wreg *r = regs; r; r = r->next){
        if(!strcmp(r->id, id)){
            // Re-registering is harmless (some programs do it on every
            // watcher restart); just say yes.
            free(id); free(service);
            return dbus_message_new_method_return(msg);
        }
    }

    struct wreg *r = calloc(1, sizeof(*r));
    if(!r || !(r->owner = strdup(sender ? sender : ""))){
        free(r); free(id); free(service);
        return dbus_message_new_error(msg, DBUS_ERROR_NO_MEMORY, "Out of memory");
    }
    r->id = id;
    r->service = service;
    r->next = regs;
    regs = r;
    warn(DEBUG_INFO, "sni watcher: registered %s (from %s)", id, r->owner);

    DBusMessage *reply = dbus_message_new_method_return(msg);
    reply_and_free(msg, reply);
    emit("StatusNotifierItemRegistered", id);
    sni_host_add_item(id, sender);
    return NULL;
}

DBusHandlerResult sni_watcher_filter(DBusMessage *msg){
    DBusMessage *reply = NULL;
    const char *iface = dbus_message_get_interface(msg);

    if(!ours) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    if(dbus_message_is_method_call(msg, SNI_WATCHER_IFACE, "RegisterStatusNotifierItem") ||
       (!iface && dbus_message_has_member(msg, "RegisterStatusNotifierItem"))){
        reply = register_item(msg);
    } else if(dbus_message_is_method_call(msg, SNI_WATCHER_IFACE, "RegisterStatusNotifierHost") ||
              (!iface && dbus_message_has_member(msg, "RegisterStatusNotifierHost"))){
        // Other hosts only need our signals, which go to everybody anyway.
        reply = dbus_message_new_method_return(msg);
        reply_and_free(msg, reply);
        reply = NULL;
        emit("StatusNotifierHostRegistered", NULL);
    } else if(dbus_message_is_method_call(msg, DBUS_INTERFACE_PROPERTIES, "Get")){
        const char *i, *name;
        DBusMessageIter it;
        if(!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &i, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID)){
            reply = dbus_message_new_error(msg, DBUS_ERROR_INVALID_ARGS, "Expected (ss)");
        } else if((reply = dbus_message_new_method_return(msg))){
            dbus_message_iter_init_append(reply, &it);
            if(strcmp(i, SNI_WATCHER_IFACE) || !append_prop(&it, name)){
                dbus_message_unref(reply);
                reply = dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_PROPERTY, "No such property");
            }
        }
    } else if(dbus_message_is_method_call(msg, DBUS_INTERFACE_PROPERTIES, "GetAll")){
        const char *i;
        DBusMessageIter it, arr, entry;
        static const char *names[] = { "RegisteredStatusNotifierItems", "IsStatusNotifierHostRegistered", "ProtocolVersion" };
        if(!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &i, DBUS_TYPE_INVALID)){
            reply = dbus_message_new_error(msg, DBUS_ERROR_INVALID_ARGS, "Expected (s)");
        } else if((reply = dbus_message_new_method_return(msg))){
            dbus_message_iter_init_append(reply, &it);
            dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &arr);
            if(!strcmp(i, SNI_WATCHER_IFACE)){
                for(size_t n = 0; n < sizeof(names)/sizeof(*names); n++){
                    dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
                    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &names[n]);
                    append_prop(&entry, names[n]);
                    dbus_message_iter_close_container(&arr, &entry);
                }
            }
            dbus_message_iter_close_container(&it, &arr);
        }
    } else if(dbus_message_is_method_call(msg, DBUS_INTERFACE_PROPERTIES, "Set")){
        reply = dbus_message_new_error(msg, DBUS_ERROR_PROPERTY_READ_ONLY, "Properties are read-only");
    } else if(dbus_message_is_method_call(msg, DBUS_INTERFACE_INTROSPECTABLE, "Introspect")){
        const char *xml = introspection;
        if((reply = dbus_message_new_method_return(msg)))
            dbus_message_append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
    } else {
        reply = dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
    }

    reply_and_free(msg, reply);
    return DBUS_HANDLER_RESULT_HANDLED;
}

Bool sni_watcher_start(void){
    DBusError err;
    if(ours) return True;
    if(!sni_bus) return False;
    dbus_error_init(&err);
    // DO_NOT_QUEUE: if a desktop environment's watcher runs, leave it be.
    int r = dbus_bus_request_name(sni_bus, SNI_WATCHER_NAME, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if(dbus_error_is_set(&err)){
        warn(DEBUG_WARN, "sni watcher: cannot request %s: %s", SNI_WATCHER_NAME, err.message);
        dbus_error_free(&err);
        return False;
    }
    if(r != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) return False;
    ours = True;
    emit("StatusNotifierHostRegistered", NULL);
    return True;
}

Bool sni_watcher_is_ours(void){
    return ours;
}

/* A bus name disappeared (NULL: the whole bus did). */
void sni_watcher_name_lost(const char *name){
    struct wreg **p = &regs;
    while(*p){
        struct wreg *r = *p;
        if(!name || !strcmp(r->owner, name) || !strcmp(r->service, name)){
            *p = r->next;
            if(name && ours){
                warn(DEBUG_INFO, "sni watcher: %s unregistered", r->id);
                emit("StatusNotifierItemUnregistered", r->id);
            }
            free_reg(r);
        } else {
            p = &r->next;
        }
    }
    if(!name) ours = False;
}

void sni_watcher_stop(void){
    if(!ours) return;
    ours = False;
    while(regs){
        struct wreg *r = regs;
        regs = r->next;
        free_reg(r);
    }
    if(sni_bus) dbus_bus_release_name(sni_bus, SNI_WATCHER_NAME, NULL);
}
