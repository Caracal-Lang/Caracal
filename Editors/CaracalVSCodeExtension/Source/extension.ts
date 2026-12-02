import * as vscode from "vscode";

export function activate(context: vscode.ExtensionContext): void
{
    const outputChannel = vscode.window.createOutputChannel("Caracal");
    context.subscriptions.push(outputChannel);

    const version: string = context.extension.packageJSON.version;
    outputChannel.appendLine(`Caracal extension ${version} started`);
}

export function deactivate(): void
{
}
