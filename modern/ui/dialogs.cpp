// SPDX-License-Identifier: AGPL-3.0-only
// dialogs.cpp — Native GTK3 modal dialogs (Password, 2FA TOTP + Trust Device,
// Text Input, MessageBox) for CppDesk Modern Desktop UI.
#include <rustdesk/ui/gtk_app.hpp>

namespace rustdesk::ui::gtk {

PasswordPromptResult show_password_dialog(GtkWindow* parent, const std::string& remote_id,
                                          const std::string& subtitle) {
    PasswordPromptResult res;
    GtkWidget* dlg = gtk_dialog_new_with_buttons(
        (tr("Password") + " — " + remote_id).c_str(), parent,
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        tr("Cancel").c_str(), GTK_RESPONSE_CANCEL, tr("OK").c_str(), GTK_RESPONSE_ACCEPT, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 380, 180);

    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);
    gtk_container_add(GTK_CONTAINER(content), box);

    if (!subtitle.empty()) {
        GtkWidget* sub = gtk_label_new(subtitle.c_str());
        gtk_label_set_xalign(GTK_LABEL(sub), 0.0f);
        gtk_box_pack_start(GTK_BOX(box), sub, FALSE, FALSE, 0);
    }

    GtkWidget* pw_entry = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(pw_entry), FALSE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(pw_entry), tr("Enter password").c_str());
    gtk_entry_set_activates_default(GTK_ENTRY(pw_entry), TRUE);
    gtk_box_pack_start(GTK_BOX(box), pw_entry, FALSE, FALSE, 0);

    GtkWidget* rem_chk = gtk_check_button_new_with_label(tr("Remember password").c_str());
    gtk_box_pack_start(GTK_BOX(box), rem_chk, FALSE, FALSE, 0);

    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dlg);

    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        res.accepted = true;
        res.password = gtk_entry_get_text(GTK_ENTRY(pw_entry));
        res.remember = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(rem_chk)) != FALSE;
    }
    gtk_widget_destroy(dlg);
    return res;
}

TotpPromptResult show_totp_dialog(GtkWindow* parent, const std::string& remote_id,
                                  bool allow_trust_device) {
    TotpPromptResult res;
    GtkWidget* dlg = gtk_dialog_new_with_buttons(
        ("2FA — " + remote_id).c_str(), parent,
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        tr("Cancel").c_str(), GTK_RESPONSE_CANCEL, tr("OK").c_str(), GTK_RESPONSE_ACCEPT, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 380, 190);

    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);
    gtk_container_add(GTK_CONTAINER(content), box);

    GtkWidget* lbl = gtk_label_new(tr("Please enter your 2FA verification code").c_str());
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);

    GtkWidget* code_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(code_entry), "000000");
    gtk_entry_set_max_length(GTK_ENTRY(code_entry), 8);
    gtk_entry_set_activates_default(GTK_ENTRY(code_entry), TRUE);
    gtk_box_pack_start(GTK_BOX(box), code_entry, FALSE, FALSE, 0);

    GtkWidget* trust_chk = gtk_check_button_new_with_label(tr("Trust this device").c_str());
    gtk_widget_set_sensitive(trust_chk, allow_trust_device ? TRUE : FALSE);
    gtk_box_pack_start(GTK_BOX(box), trust_chk, FALSE, FALSE, 0);

    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dlg);

    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        res.accepted = true;
        res.code = gtk_entry_get_text(GTK_ENTRY(code_entry));
        res.trust_this_device =
            allow_trust_device &&
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(trust_chk)) != FALSE;
    }
    gtk_widget_destroy(dlg);
    return res;
}

std::optional<std::string> show_text_input_dialog(GtkWindow* parent, const std::string& title,
                                                  const std::string& prompt,
                                                  const std::string& initial_value) {
    GtkWidget* dlg = gtk_dialog_new_with_buttons(
        title.c_str(), parent,
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        tr("Cancel").c_str(), GTK_RESPONSE_CANCEL, tr("OK").c_str(), GTK_RESPONSE_ACCEPT, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 380, 150);

    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);
    gtk_container_add(GTK_CONTAINER(content), box);

    GtkWidget* lbl = gtk_label_new(prompt.c_str());
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);

    GtkWidget* entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), initial_value.c_str());
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 0);

    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dlg);

    std::optional<std::string> result;
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        result = gtk_entry_get_text(GTK_ENTRY(entry));
    }
    gtk_widget_destroy(dlg);
    return result;
}

void show_message_dialog(GtkWindow* parent, GtkMessageType type, const std::string& title,
                         const std::string& text) {
    GtkWidget* dlg = gtk_message_dialog_new(
        parent, static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        type, GTK_BUTTONS_OK, "%s", title.c_str());
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dlg), "%s", text.c_str());
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

}  // namespace rustdesk::ui::gtk
