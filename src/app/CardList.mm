#import "CardList.h"

#import "PadNav.h"

// A table as high as everything in it. It is only here for the swipes: what scrolls is the scroll view
// around it. So all its cards are there, and where they are is known, for a controller to go to.
@interface PSCardTable : UITableView
@end

@implementation PSCardTable
- (void)setContentSize:(CGSize)size {
  const BOOL other = size.height != self.contentSize.height;
  [super setContentSize:size];
  if (other) [self invalidateIntrinsicContentSize];
}
- (CGSize)intrinsicContentSize { return CGSizeMake(UIViewNoIntrinsicMetric, self.contentSize.height); }
@end

@interface PSCardList () <UITableViewDataSource, UITableViewDelegate>
@end

// A section for each card: the space between them is then not part of what is swiped.
@implementation PSCardList {
  PSCardTable* _table;
  void (^_deleted)(NSInteger);
}

- (instancetype)initWithDeleted:(void (^)(NSInteger))deleted {
  if ((self = [super initWithFrame:CGRectZero])) {
    _deleted = [deleted copy];
    self.alwaysBounceVertical = YES;
    self.padTop = YES;
    _table = [[PSCardTable alloc] initWithFrame:CGRectZero style:UITableViewStyleInsetGrouped];
    _table.dataSource = self;
    _table.delegate = self;
    _table.scrollEnabled = NO;
    _table.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
    _table.backgroundColor = UIColor.clearColor;
    _table.separatorStyle = UITableViewCellSeparatorStyleNone;
    _table.rowHeight = UITableViewAutomaticDimension;
    _table.estimatedRowHeight = 240;
    _table.sectionHeaderTopPadding = 0;
    _table.layoutMargins = UIEdgeInsetsMake(0, 24, 0, 24);
    _table.tableHeaderView = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 1, 4)];  // (none: the system leaves a gap)
    _table.translatesAutoresizingMaskIntoConstraints = NO;
    [self addSubview:_table];
    [NSLayoutConstraint activateConstraints:@[
      [_table.topAnchor constraintEqualToAnchor:self.contentLayoutGuide.topAnchor],
      [_table.bottomAnchor constraintEqualToAnchor:self.contentLayoutGuide.bottomAnchor],
      [_table.leadingAnchor constraintEqualToAnchor:self.contentLayoutGuide.leadingAnchor],
      [_table.trailingAnchor constraintEqualToAnchor:self.contentLayoutGuide.trailingAnchor],
      [_table.widthAnchor constraintEqualToAnchor:self.frameLayoutGuide.widthAnchor],
    ]];
  }
  return self;
}

- (void)setCards:(NSArray<UIView*>*)cards {
  _cards = [cards copy];
  [_table reloadData];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView*)t { return (NSInteger)_cards.count; }
- (NSInteger)tableView:(UITableView*)t numberOfRowsInSection:(NSInteger)s { return 1; }
- (CGFloat)tableView:(UITableView*)t heightForHeaderInSection:(NSInteger)s { return CGFLOAT_MIN; }
- (CGFloat)tableView:(UITableView*)t heightForFooterInSection:(NSInteger)s { return 16; }
- (UIView*)tableView:(UITableView*)t viewForHeaderInSection:(NSInteger)s { return nil; }
- (UIView*)tableView:(UITableView*)t viewForFooterInSection:(NSInteger)s { return nil; }

- (UITableViewCell*)tableView:(UITableView*)t cellForRowAtIndexPath:(NSIndexPath*)path {
  UITableViewCell* cell = [UITableViewCell new];
  cell.selectionStyle = UITableViewCellSelectionStyleNone;
  cell.backgroundConfiguration = [UIBackgroundConfiguration clearConfiguration];
  UIView* card = _cards[(NSUInteger)path.section];
  card.translatesAutoresizingMaskIntoConstraints = NO;
  [cell.contentView addSubview:card];
  NSLayoutConstraint* low = [card.bottomAnchor constraintEqualToAnchor:cell.contentView.bottomAnchor];
  low.priority = 999;  // (while the table still goes by its estimate)
  [NSLayoutConstraint activateConstraints:@[
    [card.topAnchor constraintEqualToAnchor:cell.contentView.topAnchor],
    [card.leadingAnchor constraintEqualToAnchor:cell.contentView.leadingAnchor],
    [card.trailingAnchor constraintEqualToAnchor:cell.contentView.trailingAnchor],
    low,
  ]];
  return cell;
}

- (UISwipeActionsConfiguration*)tableView:(UITableView*)t trailingSwipeActionsConfigurationForRowAtIndexPath:(NSIndexPath*)path {
  __weak PSCardList* weakSelf = self;
  const NSInteger index = path.section;
  // (not the "destructive" style: with that the system takes the card away before the question is answered)
  UIContextualAction* bin = [UIContextualAction
      contextualActionWithStyle:UIContextualActionStyleNormal
                          title:nil
                        handler:^(UIContextualAction*, UIView*, void (^finished)(BOOL)) {
                          finished(NO);
                          PSCardList* me = weakSelf;
                          if (me) me->_deleted(index);
                        }];
  bin.image = [UIImage systemImageNamed:@"trash.fill"];
  bin.image.accessibilityLabel = @"Delete";
  bin.backgroundColor = UIColor.systemRedColor;
  UISwipeActionsConfiguration* c = [UISwipeActionsConfiguration configurationWithActions:@[ bin ]];
  c.performsFirstActionWithFullSwipe = YES;
  return c;
}

@end
