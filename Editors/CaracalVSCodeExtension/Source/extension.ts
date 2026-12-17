import * as fs from "fs";
import * as path from "path";
import * as readline from "readline";
import type { Readable } from "stream";
import * as vscode from "vscode";
import { LanguageClient, LanguageClientOptions, ServerOptions } from "vscode-languageclient/node";

let client: LanguageClient | undefined;

function isFile(filePath: string): boolean
{
    const stats = fs.statSync(filePath, { throwIfNoEntry: false });
    return stats !== undefined && stats.isFile();
}

function compilerFileName(): string
{
    if (process.platform === "win32")
        return "caracal.exe";

    return "caracal";
}

function findOnPath(fileName: string): string | undefined
{
    const folders = (process.env.PATH ?? "").split(path.delimiter);
    for (const folder of folders)
    {
        if (folder === "")
            continue;

        const filePath = path.join(folder, fileName);
        if (isFile(filePath))
            return filePath;
    }

    return undefined;
}

function writeLinesAsInfo(input: Readable, outputChannel: vscode.LogOutputChannel): void
{
    readline.createInterface({ input: input, crlfDelay: Infinity, terminal: false })
        .on("line", (line) => outputChannel.info(line));
}

async function showCompilerNotFound(compiler: string): Promise<void>
{
    const openSettings = "Open Settings";
    const choice = await vscode.window.showErrorMessage(
        `Caracal: the compiler "${compiler}" was not found. ` +
        `Set "caracal.compilerPath" or add the compiler folder to PATH.`,
        openSettings);
    if (choice === openSettings)
        await vscode.commands.executeCommand("workbench.action.openSettings", "caracal.compilerPath");
}

// without a compiler, client.start shows a notification of the library with no help for the user
function findCompiler(outputChannel: vscode.LogOutputChannel): string | undefined
{
    const compilerPath = vscode.workspace.getConfiguration("caracal").get<string>("compilerPath", "");
    let compiler: string | undefined;
    if (compilerPath === "")
    {
        compiler = findOnPath(compilerFileName());
    }
    else if (isFile(compilerPath))
    {
        compiler = compilerPath;
    }

    if (compiler === undefined)
    {
        let compilerName = compilerPath;
        if (compilerName === "")
            compilerName = "caracal";

        outputChannel.appendLine(`The compiler "${compilerName}" was not found`);
        void showCompilerNotFound(compilerName);
    }

    return compiler;
}

function startServer(outputChannel: vscode.LogOutputChannel, fileWatcher: vscode.FileSystemWatcher): void
{
    const compiler = findCompiler(outputChannel);
    if (compiler === undefined)
        return;

    const serverOptions: ServerOptions = { command: compiler, args: ["lsp"] };
    const clientOptions: LanguageClientOptions = {
        documentSelector: [{ scheme: "file", language: "caracal" }],
        synchronize: { fileEvents: fileWatcher },
        outputChannel: outputChannel,
        stdioOptions: { stdout: writeLinesAsInfo, stderr: writeLinesAsInfo },
    };
    client = new LanguageClient("caracal", "Caracal", serverOptions, clientOptions);
    outputChannel.appendLine(`Language server: "${compiler}" lsp`);

    // client writes the start error to output
    client.start().catch(() => {});
}

async function stopServer(): Promise<void>
{
    if (client === undefined)
        return;

    const stoppedClient = client;
    client = undefined;

    // a client whose start failed throws on stop
    await stoppedClient.stop().catch(() => {});
}

async function restartServer(outputChannel: vscode.LogOutputChannel, fileWatcher: vscode.FileSystemWatcher): Promise<void>
{
    outputChannel.appendLine(`The setting "caracal.compilerPath" changed`);
    await stopServer();
    startServer(outputChannel, fileWatcher);
}

export function activate(context: vscode.ExtensionContext): void
{
    const outputChannel = vscode.window.createOutputChannel("Caracal", { log: true });
    context.subscriptions.push(outputChannel);

    const version: string = context.extension.packageJSON.version;
    outputChannel.appendLine(`Caracal extension ${version} started`);

    const fileWatcher = vscode.workspace.createFileSystemWatcher("**/{*.cara,caracal.json}");
    context.subscriptions.push(fileWatcher);
    startServer(outputChannel, fileWatcher);

    let lastRestart = Promise.resolve();
    context.subscriptions.push(vscode.workspace.onDidChangeConfiguration((event) =>
    {
        if (event.affectsConfiguration("caracal.compilerPath"))
            lastRestart = lastRestart.then(() => restartServer(outputChannel, fileWatcher));
    }));
}

export function deactivate(): Thenable<void>
{
    return stopServer();
}
