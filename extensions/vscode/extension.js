const vscode = require('vscode');
const { LanguageClient } = require('vscode-languageclient/node');
const path = require('node:path');
let stopClient;
const documentSelector = [
  { scheme: 'file', language: 'manuscript' },
  { scheme: 'manuscript-stdlib', language: 'manuscript' },
];

// The command line of a task: `check` and `lint` are the two steps of `ms check`, and `fmt` only checks.
function taskArgs(operation, project) {
  if (operation === 'check') return ['check', '--only', 'types', project];
  if (operation === 'lint') return ['check', '--only', 'lint', project];
  if (operation === 'fmt') return ['fmt', project, '--check'];
  return [operation, project];
}

async function activate(context) {
  const output = vscode.window.createOutputChannel('Manuscript', { log: true });
  const watcher = vscode.workspace.createFileSystemWatcher('{**/*.ms,**/ms.toml}');
  context.subscriptions.push(output, watcher);
  const serverPath = () => vscode.workspace.getConfiguration('manuscript').get('serverPath', 'ms');
  let command = serverPath();
  const makeClient = () => new LanguageClient('manuscript', 'Manuscript', { command, args: ['lsp'] }, {
    documentSelector, synchronize: { fileEvents: watcher }, outputChannel: output,
  });
  let client = makeClient();
  let startup, restarting, shutdown, shuttingDown = false;
  const stopCurrent = async () => {
    const previous = client;
    client = undefined;
    // Failed starts can reject stop(); keep recovery and shutdown available.
    if (previous) try { await previous.stop(); } catch (error) { output.appendLine(error.message); }
  };
  stopClient = () => {
    shuttingDown = true;
    return shutdown ??= (async () => {
      await startup?.catch(() => {});
      await restarting;
      await stopCurrent();
    })();
  };
  context.subscriptions.push(vscode.workspace.registerTextDocumentContentProvider('manuscript-stdlib', {
    async provideTextDocumentContent(uri, token) {
      if (token?.isCancellationRequested) return;
      await (restarting || startup?.catch(() => {}));
      if (shuttingDown || !client || token?.isCancellationRequested) return;
      return client.sendRequest('manuscript/standardLibrarySource', { textDocument: { uri: uri.toString() } }, token);
    },
  }));
  const restartServer = () => {
    if (shuttingDown) return Promise.resolve();
    if (restarting) return restarting;
    restarting = (async () => {
      await startup.catch(() => {});
      do {
        await stopCurrent();
        if (shuttingDown) return;
        try { command = serverPath(); client = makeClient(); await client.start(); }
        catch (error) { await stopCurrent(); output.appendLine(error.message); output.show(); }
      } while (!shuttingDown && serverPath() !== command);
    })().finally(() => { restarting = undefined; });
    return restarting;
  };
  context.subscriptions.push(vscode.commands.registerCommand('manuscript.restartServer', restartServer));
  if (vscode.workspace.onDidChangeConfiguration) context.subscriptions.push(vscode.workspace.onDidChangeConfiguration((event) => {
    if (event.affectsConfiguration('manuscript.serverPath') && serverPath() !== command) restartServer();
  }));
  if (vscode.tasks) context.subscriptions.push(vscode.tasks.registerTaskProvider('manuscript', {
    async provideTasks(token) {
      if (token?.isCancellationRequested) return [];
      const manifests = await vscode.workspace.findFiles('**/ms.toml', '**/{node_modules,.git}/**', undefined, token);
      if (token?.isCancellationRequested) return [];
      const tasks = [];
      for (const manifest of manifests) for (const operation of ['check', 'build', 'test', 'lint']) {
        if (token?.isCancellationRequested) return [];
        const folder = vscode.workspace.getWorkspaceFolder(manifest);
        const definition = { type: 'manuscript', command: operation, project: manifest.fsPath };
        const task = new vscode.Task(definition, folder, `${operation}: ${path.basename(path.dirname(manifest.fsPath))}`, 'Manuscript',
          new vscode.ProcessExecution(command, taskArgs(operation, manifest.fsPath), { cwd: path.dirname(manifest.fsPath) }), ['$manuscript']);
        if (operation === 'build') task.group = vscode.TaskGroup.Build;
        if (operation === 'test') task.group = vscode.TaskGroup.Test;
        tasks.push(task);
      }
      return tasks;
    },
    resolveTask(task) {
      const definition = task.definition;
      if (!['check', 'build', 'test', 'lint', 'fmt'].includes(definition.command) || !definition.project) return;
      return new vscode.Task(definition, task.scope, task.name, 'Manuscript', new vscode.ProcessExecution(command, taskArgs(definition.command, definition.project)), ['$manuscript']);
    },
  }));
  startup = client.start().catch(async (error) => { await stopCurrent(); throw error; });
  await startup;
}
async function deactivate() { await stopClient?.(); }
module.exports = { activate, deactivate };
