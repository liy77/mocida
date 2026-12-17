/* WebKitGTK native child widget. Keep browser code out of the application UI host. */
#include "web_input.h"
#include "webview_gtk.h"
#include <webkit2/webkit2.h>

typedef struct Notice {
    MocidaWebViewResult notify;
    void *data;
    int failed;
} Notice;

static gboolean navigation(WebKitWebView *web, WebKitPolicyDecision *decision,
                           WebKitPolicyDecisionType type, gpointer unused) {
    (void)web;
    (void)unused;
    if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        webkit_policy_decision_ignore(decision);
        return TRUE;
    }
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
        WebKitNavigationAction *action = webkit_navigation_policy_decision_get_navigation_action(
            WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        WebKitURIRequest *request = webkit_navigation_action_get_request(action);
        if (!mocida_native_web_url(webkit_uri_request_get_uri(request))) {
            webkit_policy_decision_ignore(decision);
            return TRUE;
        }
    } else if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
        WebKitResponsePolicyDecision *response = WEBKIT_RESPONSE_POLICY_DECISION(decision);
        WebKitURIResponse *info = webkit_response_policy_decision_get_response(response);
        SoupMessageHeaders *headers = webkit_uri_response_get_http_headers(info);
        const char *disposition = headers ? soup_message_headers_get_one(headers, "Content-Disposition") : NULL;
        if (!webkit_response_policy_decision_is_mime_type_supported(response) ||
            (disposition && g_ascii_strncasecmp(disposition, "attachment", 10) == 0)) {
            webkit_policy_decision_ignore(decision);
            return TRUE;
        }
    }
    return FALSE; /* let WebKit handle allowed ordinary content */
}

static gboolean deny_permission(WebKitWebView *web, WebKitPermissionRequest *request, gpointer data) {
    (void)web;
    (void)data;
    webkit_permission_request_deny(request);
    return TRUE;
}

static void deny_download(WebKitWebContext *context, WebKitDownload *download, gpointer unused) {
    (void)context;
    (void)unused;
    webkit_download_cancel(download);
}

static gboolean deny_file(WebKitWebView *web, WebKitFileChooserRequest *request, gpointer data) {
    (void)web;
    (void)data;
    webkit_file_chooser_request_cancel(request);
    return TRUE;
}

static gboolean load_failed(WebKitWebView *web, WebKitLoadEvent status, const gchar *url,
                            GError *error, gpointer data) {
    (void)web;
    (void)status;
    (void)url;
    (void)error;
    ((Notice *)data)->failed = 1;
    return FALSE; /* WebKit can still show its stock error page */
}

static void finished(WebKitWebView *web, WebKitLoadEvent status, gpointer data) {
    Notice *notice = data;
    if (status == WEBKIT_LOAD_STARTED) notice->failed = 0;
    if (status == WEBKIT_LOAD_FINISHED && !notice->failed && notice->notify)
        notice->notify(notice->data, 1, webkit_web_view_get_title(web));
}

GtkWidget *mocida_gtk_webview_create(const char *url, MocidaWebViewResult result, void *data) {
    WebKitWebContext *context = webkit_web_context_new_ephemeral();
    g_signal_connect(context, "download-started", G_CALLBACK(deny_download), NULL);
    WebKitWebView *web = WEBKIT_WEB_VIEW(webkit_web_view_new_with_context(context));
    g_object_unref(context);
    WebKitSettings *preferences = webkit_web_view_get_settings(web);
    webkit_settings_set_enable_developer_extras(preferences, FALSE);
    webkit_settings_set_javascript_can_open_windows_automatically(preferences, FALSE);
    g_signal_connect(web, "decide-policy", G_CALLBACK(navigation), NULL);
    g_signal_connect(web, "permission-request", G_CALLBACK(deny_permission), NULL);
    g_signal_connect(web, "run-file-chooser", G_CALLBACK(deny_file), NULL);
    Notice *notice = g_new0(Notice, 1);
    notice->notify = result;
    notice->data = data;
    g_object_set_data_full(G_OBJECT(web), "mocida-web-result", notice, g_free);
    g_signal_connect(web, "load-failed", G_CALLBACK(load_failed), notice);
    g_signal_connect(web, "load-changed", G_CALLBACK(finished), notice);
    webkit_web_view_load_uri(web, url);
    return GTK_WIDGET(web);
}
