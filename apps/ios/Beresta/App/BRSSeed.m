#import "App/BRSSeed.h"

@implementation BRSSeed

+ (void)seedIfRequested:(BRSLibrary *)library {
	if (![NSUserDefaults.standardUserDefaults boolForKey:@"BRSSeed"])
		return;
	BRSNoteQuery *all = [[BRSNoteQuery alloc] init];
	if ([library noteCountForQuery:all] == 0)
		[self seed:library];
}

+ (void)seed:(BRSLibrary *)library {
	NSString *work = [library createFolderNamed:@"Робота" error:NULL];
	NSString *home = [library createFolderNamed:@"Дім" error:NULL];
	[library createFolderNamed:@"Подорожі" error:NULL];

	[library createNoteInFolder:home text:@"# Покупки\n- [ ] молоко\n- [x] хліб\n- [ ] яблука #дім" error:NULL];
	[library createNoteInFolder:work
						   text:@"# План на тиждень\n"
								 "## Понеділок\n"
								 "1. Зустріч о **10:00**\n"
								 "2. Перевірити *звіт* і ~~старі~~ нові задачі\n"
								 "3. `make test` перед злиттям\n"
								 "\n"
								 "> Цитата: роби добре, а погано й саме вийде.\n"
								 "\n"
								 "| Задача | Хто | Стан |\n"
								 "| ------ | --- | ---- |\n"
								 "| Звіт   | Оля | ✅   |\n"
								 "| Демо   | Ігор | ⏳  |\n"
								 "\n"
								 "#робота #план"
						  error:NULL];
	[library createNoteInFolder:nil
						   text:@"# Ідеї\n"
								 "Посилання: [Beresta](https://example.org) і https://gnome.org\n"
								 "\n"
								 "```\nкод у блоці\nдругий рядок\n```\n"
								 "\n"
								 "---\n"
								 "Кінець."
						  error:NULL];
	NSString *pinned =
			[library createNoteInFolder:nil
								   text:@"Без назви, лише текст про щось дуже довге, щоб уривок у списку обрізався десь посередині рядка"
								  error:NULL];
	if (pinned)
		[library pinNote:pinned pinned:YES error:NULL];
	NSString *old = [library createNoteInFolder:work text:@"# Стара нотатка\nУ кошику" error:NULL];
	if (old)
		[library trashNote:old error:NULL];
}

@end
