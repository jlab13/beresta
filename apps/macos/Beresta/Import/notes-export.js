// Reads Apple Notes for the import (osascript -l JavaScript notes-export.js): only reads, never
// changes a note. Writes JSON lines to stdout as it goes:
//   {"total": n}                      first: how many notes there are
//   {"note": {...}}                   one per note (see below)
//   {"done": true}                    last
// A note: id, account, folder (the path of folder names from the account, [] for its default
// folder), name, created and modified (ms since 1970), locked (password protected: no body),
// html (the body), attachments ([{name, url}]: what the body does not hold itself).
// Folders named as the trash in the languages Notes uses here are skipped.

ObjC.import('Foundation');

const TRASH = new Set(['Recently Deleted', 'Нещодавно видалені', 'Недавно удаленные', 'Zuletzt gelöscht', 'Suppressions récentes']);

function out(obj) {
	const s = $(JSON.stringify(obj) + '\n');
	$.NSFileHandle.fileHandleWithStandardOutput.writeData(s.dataUsingEncoding($.NSUTF8StringEncoding));
}

function attempt(f, fallback) {
	try {
		return f();
	} catch (e) {
		return fallback;
	}
}

function run(argv) {
	const Notes = Application('Notes');
	const jobs = [];
	const seenFolders = new Set();
	let total = 0;

	for (const account of Notes.accounts()) {
		const accountName = attempt(() => account.name(), '');
		const defaultID = attempt(() => account.defaultFolder().id(), null);
		// every folder once, nested ones too (whether the account lists them or not)
		const queue = attempt(() => account.folders(), []).slice();
		while (queue.length) {
			const folder = queue.shift();
			const id = attempt(() => folder.id(), null);
			if (!id || seenFolders.has(id))
				continue;
			seenFolders.add(id);
			for (const sub of attempt(() => folder.folders(), []))
				queue.push(sub);
			// the path: names up the containers until the account; a folder in the trash is skipped
			const path = [];
			let f = folder, trashed = false;
			for (let depth = 0; depth < 32; depth++) {
				const name = attempt(() => f.name(), '');
				if (TRASH.has(name))
					trashed = true;
				path.unshift(name);
				const up = attempt(() => f.container(), null);
				if (!up || attempt(() => up.class(), '') !== 'folder')
					break;
				f = up;
			}
			if (trashed)
				continue;
			const notes = folder.notes;
			const count = attempt(() => notes.length, 0);
			if (!count)
				continue;
			total += count;
			jobs.push({ folder, notes, account: accountName, path: id === defaultID ? [] : path });
		}
	}
	out({ total });

	const seenNotes = new Set();
	for (const job of jobs) {
		// one Apple event per property for the whole folder; the bodies one by one (they are large)
		const ids = attempt(() => job.notes.id(), []);
		const names = attempt(() => job.notes.name(), []);
		const created = attempt(() => job.notes.creationDate(), []);
		const modified = attempt(() => job.notes.modificationDate(), []);
		const locked = attempt(() => job.notes.passwordProtected(), []);
		for (let i = 0; i < ids.length; i++) {
			if (seenNotes.has(ids[i]))
				continue;
			seenNotes.add(ids[i]);
			const note = job.notes[i];
			const isLocked = !!locked[i];
			const attachments = [];
			if (!isLocked)
				for (const a of attempt(() => note.attachments(), []))
					attachments.push({ name: attempt(() => a.name(), '') || '', url: attempt(() => a.url(), null) || null });
			out({
				note: {
					id: ids[i],
					account: job.account,
					folder: job.path,
					name: names[i] || '',
					created: created[i] ? created[i].getTime() : 0,
					modified: modified[i] ? modified[i].getTime() : 0,
					locked: isLocked,
					html: isLocked ? '' : attempt(() => note.body(), ''),
					attachments,
				},
			});
		}
	}
	out({ done: true });
}
